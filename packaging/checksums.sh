#!/bin/sh
# Write one CHECKSUMS.txt covering every artifact argument.
# Usage: checksums.sh <artifact> [<artifact> ...]
#
# CHECKSUMS.txt lands in the current directory with one
# "<sha256>  <basename>" line per artifact, sorted by
# basename, LF endings. A release ships this single file
# beside its artifacts instead of one .sha256 file per
# artifact; users verify with:
#   grep '<artifact>' CHECKSUMS.txt | sha256sum -c -
#   sha256sum -c CHECKSUMS.txt
# Duplicate basenames are rejected: two artifacts with one
# name would make the file ambiguous. The output is written
# to a temporary name and renamed, so a failure never leaves
# a partial CHECKSUMS.txt behind.
set -eu

if [ "$#" -eq 0 ]; then
  echo "usage: checksums.sh <artifact> [<artifact> ...]" >&2
  exit 2
fi

for file in "$@"; do
  if [ ! -f "$file" ]; then
    echo "checksums.sh: not a file: $file" >&2
    exit 1
  fi
  base=$(basename -- "$file")
  if [ "$base" = "CHECKSUMS.txt" ]; then
    echo "checksums.sh: CHECKSUMS.txt cannot list itself" >&2
    exit 1
  fi
  seen=0
  for other in "$@"; do
    if [ "$(basename -- "$other")" = "$base" ]; then
      seen=$((seen + 1))
    fi
  done
  if [ "$seen" -gt 1 ]; then
    echo "checksums.sh: duplicate artifact name: $base" >&2
    exit 1
  fi
done

if command -v sha256sum >/dev/null 2>&1; then
  hash_file() {
    digest=$(sha256sum -- "$1")
    printf '%s' "${digest%% *}"
  }
elif command -v shasum >/dev/null 2>&1; then
  hash_file() {
    digest=$(shasum -a 256 "$1")
    printf '%s' "${digest%% *}"
  }
else
  echo "checksums.sh: sha256sum or shasum is required" >&2
  exit 1
fi

names=$(
  for file in "$@"; do
    basename -- "$file"
  done | LC_ALL=C sort
)

tmp="CHECKSUMS.txt.tmp.$$"
trap 'rm -f "$tmp"' EXIT HUP INT TERM
: > "$tmp"
printf '%s\n' "$names" | while IFS= read -r name; do
  for file in "$@"; do
    if [ "$(basename -- "$file")" = "$name" ]; then
      digest=$(hash_file "$file")
      printf '%s  %s\n' "$digest" "$name" >> "$tmp"
    fi
  done
done
mv "$tmp" CHECKSUMS.txt
trap - EXIT HUP INT TERM
