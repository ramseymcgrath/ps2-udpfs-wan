#!/usr/bin/env bash
# Write the cover index ps2sync uses to cache cover art on the PS2's HDD.
# Lists every <share>/ART/*_COV.png as "<sha256> <name>" in
# <share>/NEUTRINO-V2/covers.idx. Re-sign the manifest afterwards with
# mkmanifest.sh so the index is covered by the signature.
# Usage: mkcovers.sh <share root>
set -euo pipefail
SHARE="${1:?usage: mkcovers.sh <share root>}"
cd "$SHARE/ART"
OUT="$SHARE/NEUTRINO-V2/covers.idx"
find . -maxdepth 1 -type f -name '*_COV.png' -printf '%f\n' | LC_ALL=C sort |
  xargs -r -d '\n' sha256sum | awk '{print $1 " " $2}' > "$OUT.tmp"
mv "$OUT.tmp" "$OUT"
echo "$(wc -l < "$OUT") covers in $OUT"
