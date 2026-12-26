#!/usr/bin/env bash
# Build udpfsd for every platform (CGO_ENABLED=0: CSO/ZSO, no CHD) and zip each
# binary with its start script, the quick start guide, udpfsd/README.md and the
# license as dist/udpfsd-<os>-<arch>-<version>.zip.
# Usage: build-udpfsd.sh <version>
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION="${1:?usage: build-udpfsd.sh <version>}"
DIST="$ROOT/dist"
mkdir -p "$DIST"
. "$ROOT/scripts/release/links.sh"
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
  if [[ "$bin" == *.exe ]]; then
    sed 's/$/\r/' "$ROOT/scripts/start-server.bat" > "$tmp/start-server.bat"
  else
    cp "$ROOT/scripts/start-server.sh" "$tmp/"
  fi
  github_links "$ROOT/docs/QUICKSTART.md" docs > "$tmp/QUICKSTART.md"
  github_links ../README.md udpfsd > "$tmp/README.md"
  cp ../LICENSE "$tmp/LICENSE.txt"
  rm -f "$DIST/${bin%.exe}-$VERSION.zip"
  (cd "$tmp" && zip -q -X "$DIST/${bin%.exe}-$VERSION.zip" ./*)
done
ls "$DIST"/udpfsd-*
