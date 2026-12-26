#!/usr/bin/env bash
# Assemble dist/ps2-udpfs-wan-<version>.zip from stage/ps2 (build-neutrino.sh,
# build-nhddl.sh) and the docs, examples and scripts in this repo.
# Usage: package.sh <version>
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION="${1:?usage: package.sh <version>}"
NAME="ps2-udpfs-wan-$VERSION"
PKG="$ROOT/stage/$NAME"
for f in ps2/ps2sync.elf ps2/neutrino/neutrino.elf ps2/neutrino/nhddl-v2.elf ps2/neutrino/ps2sync-boot.elf ps2/POPS/POPSTARTER/usbd.irx; do
  [ -f "$ROOT/stage/$f" ] || { echo "missing stage/$f" >&2; exit 1; }
done
rm -rf "$PKG"
mkdir -p "$PKG/server" "$PKG/scripts" "$PKG/licenses"
cp -R "$ROOT/stage/ps2" "$PKG/ps2"
mv "$PKG/ps2/POPS" "$PKG/server/POPS"
cp "$ROOT/examples/nhddl.yaml" "$PKG/ps2/neutrino/nhddl.yaml.example"
cp "$ROOT/examples/compose.yml" "$PKG/server/compose.example.yml"
cp "$ROOT/examples/keys.example" "$PKG/server/keys.example"
cp "$ROOT"/scripts/{mkmanifest.sh,mkcovers.py,mkcheats.py,ps2hdd-boot.sh} "$PKG/scripts/"
. "$ROOT/scripts/release/links.sh"
source_links "$ROOT/README.md" > "$PKG/README.md"
mkdir -p "$PKG/docs"
for f in "$ROOT"/docs/*.md; do
  source_links "$f" > "$PKG/docs/${f##*/}"
done
cp "$ROOT/udpfsd/LICENSE" "$PKG/licenses/udpfsd-BSD-2.txt"
cp "$ROOT/neutrino/LICENSE" "$PKG/licenses/neutrino-AFL-3.0.txt"
cp "$ROOT/neutrino/iop/pops/LICENSE" "$PKG/licenses/udpfs-assault-AFL-2.0.txt"
cp "$ROOT/nhddl/LICENSE" "$PKG/licenses/nhddl-AFL-3.0.txt"
cp "$ROOT/nhddl/iop/mmceman/LICENSE" "$PKG/licenses/mmceman-MIT.txt"
(cd "$PKG" && find . -type f ! -name SHA256SUMS | LC_ALL=C sort | sed 's|^\./||' | xargs sha256sum > SHA256SUMS)
mkdir -p "$ROOT/dist"
rm -f "$ROOT/dist/$NAME.zip"
(cd "$ROOT/stage" && zip -q -r -X "$ROOT/dist/$NAME.zip" "$NAME")
ls -l "$ROOT/dist/$NAME.zip"
