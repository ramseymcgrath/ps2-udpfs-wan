#!/usr/bin/env bash
# Run ON the server: write MANIFEST.txt and MANIFEST.sha256 for ps2sync.
# MANIFEST.txt is in sha256sum format, with paths relative to the folder (the
# drive's neutrino/ has the same layout). Run this again after any file change.
# Skips MANIFEST.*, ps2sync.elf and *.sync-tmp.
# The first line is "# serial N", and N grows with every run. A ps2sync with a
# key refuses a manifest older than the last one it synced (no replay).
#
# With a keys file it also writes MANIFEST.sig: HMAC-SHA-256 with the udpfs
# key over "ps2sync-manifest-v1\n" + MANIFEST.txt (neutrino ps2sync/src/hmac.h).
# A ps2sync that has a key refuses a manifest without a valid signature.
# The keys file is udpfsd's (-keys), with "<mac> <32 hex>" lines. The "*" line
# is used, or the one for --device <mac>. The key is never printed.
#
# Usage: mkmanifest.sh <dir> [--keys <udpfsd keys file> [--device <mac>]]
#        (MANIFEST_KEYS=<file> works in place of --keys)
set -euo pipefail
DIR="${1:?usage: mkmanifest.sh <NEUTRINO-V2 dir> [--keys <file> [--device <mac>]]}"
shift
KEYS="${MANIFEST_KEYS:-}"
DEVICE="*"
while [ $# -gt 0 ]; do
  case "$1" in
    --keys) KEYS="${2:?--keys needs a file}"; shift 2 ;;
    --device) DEVICE="${2:?--device needs a MAC}"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if [ -n "$KEYS" ]; then
  KEYS="$(realpath "$KEYS")"
  [ -r "$KEYS" ] || { echo "cannot read keys file $KEYS" >&2; exit 1; }
fi
cd "$DIR"
if [ -z "$KEYS" ] && [ -e MANIFEST.sig ]; then
  # it has to be signed again, since every console with a key refuses a new
  # manifest with an old signature
  echo "$DIR has a MANIFEST.sig: pass --keys <udpfsd keys file> to sign again" >&2
  exit 1
fi
LIST="$(mktemp)"
trap 'rm -f "$LIST" MANIFEST.txt.tmp MANIFEST.sha256.tmp MANIFEST.sig.tmp' EXIT
if [ -n "$(find . -name $'*\n*' -print -quit)" ]; then
  echo "refusing: a file name has a newline" >&2
  exit 1
fi
find . -type f ! -path './MANIFEST.*' ! -path './ps2sync.elf' ! -name '*.sync-tmp' -printf '%P\n' \
  | LC_ALL=C sort > "$LIST"
if grep -qE '[\\:]|^\.\.|/\.\./' "$LIST"; then
  echo "refusing: a path has '\\', ':' or '..'" >&2
  exit 1
fi
[ -s "$LIST" ] || { echo "no files in $DIR" >&2; exit 1; }
# The updater refuses a whole manifest that breaks one of its limits, so check
# them before anything is replaced. The numbers come from
# neutrino/ps2sync/src/manifest.h (MANIFEST_MAX_ENTRIES, MANIFEST_MAX_PATH) and
# neutrino/ps2sync/src/sync.h (SYNC_MAX_FILE). Lengths are in bytes, and names
# differ in case only when they differ in A-Z, as the updater compares them.
LC_ALL=C
MAX_ENTRIES=128
MAX_PATH=160
MAX_FILE=$((8 * 1024 * 1024))
declare -A SEEN=()
COUNT=0
while IFS= read -r f; do
  COUNT=$((COUNT + 1))
  if [ "${#f}" -ge "$MAX_PATH" ]; then
    echo "refusing: path is ${#f} bytes, the updater takes at most $((MAX_PATH - 1)): $f" >&2
    exit 1
  fi
  if [ "$(wc -c < "$f")" -gt "$MAX_FILE" ]; then
    echo "refusing: $f is over $MAX_FILE bytes (8 MiB), the updater's limit" >&2
    exit 1
  fi
  if [ -n "${SEEN[${f,,}]:-}" ]; then
    echo "refusing: '$f' and '${SEEN[${f,,}]}' differ only in case, and the updater refuses both" >&2
    exit 1
  fi
  SEEN[${f,,}]="$f"
done < "$LIST"
if [ "$COUNT" -gt "$MAX_ENTRIES" ]; then
  echo "refusing: $COUNT files, the updater takes at most $MAX_ENTRIES" >&2
  exit 1
fi
# serial: seconds since 1970, and always above the previous manifest's
SERIAL="$(date +%s)"
PREV="$(sed -n '1s/^# serial \([0-9]\{1,10\}\)$/\1/p' MANIFEST.txt 2>/dev/null || true)"
if [ -n "$PREV" ] && [ "$PREV" -ge "$SERIAL" ]; then
  SERIAL=$((PREV + 1))
fi
echo "# serial $SERIAL" > MANIFEST.txt.tmp
while IFS= read -r f; do
  sha256sum -- "$f" >> MANIFEST.txt.tmp
done < "$LIST"
grep -v '^#' MANIFEST.txt.tmp | sha256sum --quiet -c
# make and check everything before replacing anything
sha256sum MANIFEST.txt.tmp | sed 's/MANIFEST\.txt\.tmp$/MANIFEST.txt/' > MANIFEST.sha256.tmp
if [ -n "$KEYS" ]; then
  python3 -I -c '
import hashlib, hmac, os, sys
keys, device = sys.argv[1], sys.argv[2].lower()
key = None
with open(keys) as f:
    for line in f:
        part = line.split("#", 1)[0].split()
        if len(part) == 2 and part[0].lower() == device:
            key = part[1]
try:
    k = bytes.fromhex(key or "")
except ValueError:
    k = b""
if len(k) != 16:
    sys.exit("no 32-hex-digit key for %s in %s" % (device, keys))
with open("MANIFEST.txt.tmp", "rb") as f:
    mac = hmac.new(k, b"ps2sync-manifest-v1\n" + f.read(), hashlib.sha256).hexdigest()
with open("MANIFEST.sig.tmp", "w") as f:
    f.write(mac + "  MANIFEST.txt\n")
print("MANIFEST.sig made (key for %s)" % device)
' "$KEYS" "$DEVICE"
fi
# a reader between these renames sees a mismatch and syncs nothing
mv MANIFEST.txt.tmp MANIFEST.txt
mv MANIFEST.sha256.tmp MANIFEST.sha256
[ -z "$KEYS" ] || mv MANIFEST.sig.tmp MANIFEST.sig
sha256sum --quiet -c MANIFEST.sha256
echo "serial $SERIAL"
echo "$DIR: $(wc -l < MANIFEST.txt) files"
cat MANIFEST.txt
cat MANIFEST.sha256
