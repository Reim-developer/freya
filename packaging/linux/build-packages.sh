#!/bin/sh
# Build .deb and .rpm from an extracted dist tree.
# Usage: build-packages.sh <dist-root> <version> <arch> <out-dir>
set -eu
root="$1"
version="$2"
arch="$3"
out="$4"
mkdir -p "$out"
script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
repo_root="$(CDPATH= cd -- "$script_dir/../.." && pwd)"
icon="$repo_root/assets/freya-256.png"

# Debian package with dpkg-deb.
deb_root="$(mktemp -d)"
mkdir -p "$deb_root/usr/bin" "$deb_root/usr/share/freya" \
  "$deb_root/usr/include" "$deb_root/DEBIAN" \
  "$deb_root/usr/share/icons/hicolor/256x256/apps"
cp "$root/bin/freya" "$deb_root/usr/bin/freya"
cp "$root/bin/freya-lsp" "$deb_root/usr/bin/freya-lsp"
cp "$icon" "$deb_root/usr/share/icons/hicolor/256x256/apps/freya.png"
cp -R "$root/share/freya/std" "$deb_root/usr/share/freya/std"
cp "$root/include/Freya.h" "$deb_root/usr/include/Freya.h"
cat > "$deb_root/DEBIAN/control" <<CONTROL
Package: freya
Version: $version
Section: devel
Priority: optional
Architecture: $arch
Maintainer: Scheherazade <contact.kaxtr@gmail.com>
Description: Freya programming language
 A statically typed language with a JIT, macros, async,
 threads, and an FFI.
CONTROL
chmod 755 "$deb_root/DEBIAN"
dpkg-deb --build "$deb_root" "$out/freya_${version}_${arch}.deb"

# The built payload, not the staging tree, is the contract:
# both binaries must be inside the package that ships.
deb_contents="$(dpkg-deb -c "$out/freya_${version}_${arch}.deb")"
for binary in freya freya-lsp; do
  printf '%s\n' "$deb_contents" | grep -q " \./usr/bin/$binary\$" || {
    echo "build-packages: deb payload lacks usr/bin/$binary" >&2
    exit 1
  }
done

# RPM package with rpmbuild when available. RPM architecture
# names differ from Debian ones.
case "$arch" in
  amd64) rpm_arch=x86_64 ;;
  arm64) rpm_arch=aarch64 ;;
  *) rpm_arch="$arch" ;;
esac
if command -v rpmbuild >/dev/null 2>&1; then
  rpm_root="$(mktemp -d)"
  mkdir -p "$rpm_root/BUILD" "$rpm_root/RPMS" "$rpm_root/SOURCES" \
    "$rpm_root/SPECS" "$rpm_root/SRPMS" "$rpm_root/root/usr/bin" \
    "$rpm_root/root/usr/share/freya" "$rpm_root/root/usr/include" \
    "$rpm_root/root/usr/share/icons/hicolor/256x256/apps"
  cp "$root/bin/freya" "$rpm_root/root/usr/bin/freya"
  cp "$root/bin/freya-lsp" "$rpm_root/root/usr/bin/freya-lsp"
  cp "$icon" \
    "$rpm_root/root/usr/share/icons/hicolor/256x256/apps/freya.png"
  cp -R "$root/share/freya/std" "$rpm_root/root/usr/share/freya/std"
  cp "$root/include/Freya.h" "$rpm_root/root/usr/include/Freya.h"
  cat > "$rpm_root/SPECS/freya.spec" <<SPEC
Name: freya
Version: $version
Release: 1
Summary: Freya programming language
License: Apache-2.0
BuildArch: $rpm_arch
%description
A statically typed language with a JIT, macros, async,
threads, and an FFI.
%install
cp -R $rpm_root/root/* %{buildroot}/
%files
/usr/bin/freya
/usr/bin/freya-lsp
/usr/share/freya/std
/usr/include/Freya.h
/usr/share/icons/hicolor/256x256/apps/freya.png
SPEC
  rpmbuild --define "_topdir $rpm_root" -bb \
    "$rpm_root/SPECS/freya.spec"
  cp "$rpm_root"/RPMS/*/*.rpm "$out/"
  rpm_contents="$(rpm -qpl "$out/freya-$version-1.$rpm_arch.rpm")"
  for binary in freya freya-lsp; do
    printf '%s\n' "$rpm_contents" | grep -qx "/usr/bin/$binary" || {
      echo "build-packages: rpm payload lacks /usr/bin/$binary" >&2
      exit 1
    }
  done
fi
