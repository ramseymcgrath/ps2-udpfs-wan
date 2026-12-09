#!/usr/bin/env bash
# Build udpfsd for every platform (CGO_ENABLED=0: CSO/ZSO, no CHD) and zip each
# binary with udpfsd/README.md as dist/udpfsd-<os>-<arch>-<version>.zip.
# Usage: build-udpfsd.sh <version>
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION="${1:?usage: build-udpfsd.sh <version>}"
DIST="$ROOT/dist"
mkdir -p "$DIST"
cd "$ROOT/udpfsd"
rm -rf build
CGO_ENABLED=0 make VERSION="$VERSION" all
cd build
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
for bin in udpfsd-*; do
  out=udpfsd; [[ "$bin" == *.exe ]] && out=udpfsd.exe
  rm -f "$tmp"/*
  cp "$bin" "$tmp/$out"
  cp ../README.md "$tmp/"
  rm -f "$DIST/${bin%.exe}-$VERSION.zip"
  (cd "$tmp" && zip -q -X "$DIST/${bin%.exe}-$VERSION.zip" "$out" README.md)
done
ls "$DIST"/udpfsd-*
