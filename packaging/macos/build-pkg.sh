#!/bin/sh
# Build a .pkg installer from an extracted dist tree.
# Usage: build-pkg.sh <dist-root> <version> <out-dir>
set -eu
root="$1"
version="$2"
out="$3"
mkdir -p "$out"
stage="$(mktemp -d)"
mkdir -p "$stage/usr/local/bin" "$stage/usr/local/share/freya" \
  "$stage/usr/local/include"
cp "$root/bin/freya" "$stage/usr/local/bin/freya"
cp -R "$root/share/freya/std" "$stage/usr/local/share/freya/std"
cp "$root/include/Freya.h" "$stage/usr/local/include/Freya.h"
pkgbuild --root "$stage" --identifier dev.freya.freya \
  --version "$version" --install-location / \
  "$out/freya-$version.pkg"
