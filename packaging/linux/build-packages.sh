#!/bin/sh
# Build .deb and .rpm from an extracted dist tree.
# Usage: build-packages.sh <dist-root> <version> <arch> <out-dir>
set -eu
root="$1"
version="$2"
arch="$3"
out="$4"
mkdir -p "$out"

# Debian package with dpkg-deb.
deb_root="$(mktemp -d)"
mkdir -p "$deb_root/usr/bin" "$deb_root/usr/share/freya" \
  "$deb_root/usr/include" "$deb_root/DEBIAN"
cp "$root/bin/freya" "$deb_root/usr/bin/freya"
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
    "$rpm_root/root/usr/share/freya" "$rpm_root/root/usr/include"
  cp "$root/bin/freya" "$rpm_root/root/usr/bin/freya"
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
/usr/share/freya/std
/usr/include/Freya.h
SPEC
  rpmbuild --define "_topdir $rpm_root" -bb \
    "$rpm_root/SPECS/freya.spec"
  cp "$rpm_root"/RPMS/*/*.rpm "$out/"
fi
