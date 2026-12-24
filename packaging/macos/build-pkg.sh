#!/bin/sh
# Build a .pkg installer from an extracted dist tree.
# Usage: build-pkg.sh <dist-root> <version> <out-dir>
#
# The payload is one component package (pkgbuild); the
# shipped installer wraps it with productbuild so
# Installer.app presents the Freya mascot background and
# welcome text from packaging/macos/resources. The
# text-free mascot icon also ships in the payload under
# share/freya/freya.icns.
set -eu
root="$1"
version="$2"
out="$3"
script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
repo_root="$(CDPATH= cd -- "$script_dir/../.." && pwd)"
mkdir -p "$out"
stage="$(mktemp -d)"
mkdir -p "$stage/usr/local/bin" "$stage/usr/local/share/freya" \
  "$stage/usr/local/include"
cp "$root/bin/freya" "$stage/usr/local/bin/freya"
cp "$root/bin/freya-lsp" "$stage/usr/local/bin/freya-lsp"
cp -R "$root/share/freya/std" "$stage/usr/local/share/freya/std"
cp "$root/include/Freya.h" "$stage/usr/local/include/Freya.h"
cp "$repo_root/assets/freya.icns" \
  "$stage/usr/local/share/freya/freya.icns"
work="$(mktemp -d)"
pkgbuild --root "$stage" --identifier dev.freya.freya \
  --version "$version" --install-location / \
  "$work/freya-component.pkg"
# The built payload, not the staging tree, is the contract:
# both binaries must be inside the component package.
pkg_contents="$(pkgutil --payload-files "$work/freya-component.pkg")"
for binary in freya freya-lsp; do
  printf '%s\n' "$pkg_contents" | grep -qxF "./usr/local/bin/$binary" || {
    echo "build-pkg: pkg payload lacks usr/local/bin/$binary" >&2
    exit 1
  }
done
sed "s/__VERSION__/$version/" \
  "$script_dir/distribution.xml" > "$work/distribution.xml"
productbuild --distribution "$work/distribution.xml" \
  --resources "$script_dir/resources" \
  --package-path "$work" \
  "$out/freya-$version.pkg"
