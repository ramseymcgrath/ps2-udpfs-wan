#!/usr/bin/env bash
# Run ON the server, as root, with the PS2's HDD plugged in: set the PS2 up to
# run ps2sync at boot (OSDMenu MBR, PSBBN Definitive layout).
#
#   ps2hdd-boot.sh <disk> inspect
#       Read only: copies __sysconf/osdmenu/OSDMBR.CNF and a listing of
#       __system/launcher into a backup folder and prints the boot_* lines.
#
#   ps2hdd-boot.sh <disk> install [--button r2|auto|...] [--next <path>]...
#                  [--next-arg <arg>]... [--elf <ps2sync.elf>] [--yes]
#       Backs up OSDMBR.CNF, copies ps2sync.elf to
#       hdd0:__system:pfs:launcher/PS2SYNC.ELF and points boot_<button> at it:
#           boot_<button>      = hdd0:__system:pfs:launcher/PS2SYNC.ELF
#           boot_<button>_arg1 = -boot
#           boot_<button>_argN = next=<path>  (each --next, in order)
#           then "--" and each --next-arg (passed on to the next program)
#       --next paths must be on the exFAT drive (mass0:/...), the only one
#       ps2sync can open. The default button is r2, so you can try it before
#       you make it the automatic boot (--button auto). Without --yes it only
#       shows the change. Other boot_* entries are kept as they are.
#
# <disk> is the whole PS2 disk (e.g. /dev/sdX) and must have an APA
# partition table. Uses "PFS Fuse.elf" from PSBBN-Definitive-Project
# (PSBBN_DIR, default ~/PSBBN-Definitive-Project of the user running sudo).
set -euo pipefail

DISK="${1:?usage: ps2hdd-boot.sh <disk> inspect|install [options]}"
CMD="${2:?usage: ps2hdd-boot.sh <disk> inspect|install [options]}"
shift 2
OWNER="${SUDO_USER:-root}"
OWNER_HOME="$(getent passwd "$OWNER" | cut -d: -f6)"
PSBBN_DIR="${PSBBN_DIR:-$OWNER_HOME/PSBBN-Definitive-Project}"
PFS_FUSE="$PSBBN_DIR/scripts/helper/PFS Fuse.elf"
HERE="$(cd "$(dirname "$0")" && pwd)"
ELF="$HERE/../neutrino/ps2sync/ps2sync.elf"
BUTTON=r2
NEXT=()
NEXT_ARGS=()
YES=0
while [ $# -gt 0 ]; do
  case "$1" in
    --button) BUTTON="${2:?}"; shift 2 ;;
    --next) NEXT+=("${2:?}"); shift 2 ;;
    --next-arg) NEXT_ARGS+=("${2:?}"); shift 2 ;;
    --elf) ELF="${2:?}"; shift 2 ;;
    --yes) YES=1; shift ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[ ${#NEXT[@]} -gt 0 ] || NEXT=("mass0:/neutrino/nhddl-v2.elf")
for n in "${NEXT[@]}"; do
  # ps2sync only has the exFAT (bdm) drivers, so it can't open hdd0: or pfs: paths
  case "$n" in
    *[[:space:]]*) echo "--next $n: no spaces or newlines" >&2; exit 2 ;;
    mass[0-9]:/*) ;;
    *) echo "--next $n: must be a mass0:/ path (the exFAT drive ps2sync mounts)" >&2; exit 2 ;;
  esac
done
for a in "${NEXT_ARGS[@]}"; do
  case "$a" in *$'\n'*|*$'\r'*) echo "--next-arg: no newlines" >&2; exit 2 ;; esac
done

[ "$(id -u)" = 0 ] || { echo "run as root (sudo)" >&2; exit 1; }
[ -x "$PFS_FUSE" ] || { echo "no $PFS_FUSE" >&2; exit 1; }
[ -b "$DISK" ] || { echo "$DISK is not a block device" >&2; exit 1; }
[ "$(lsblk -dno TYPE "$DISK")" = disk ] || { echo "$DISK is not a whole disk" >&2; exit 1; }
if lsblk -no MOUNTPOINT "$DISK" | grep -q .; then
  echo "$DISK (or a partition on it) is mounted; unmount it first" >&2
  exit 1
fi
# APA header: "APA\0" at byte 4 of the first sector
if [ "$(dd if="$DISK" bs=1 skip=4 count=3 status=none)" != APA ]; then
  echo "$DISK has no APA partition table: not a PS2 disk, refusing" >&2
  exit 1
fi
case "$BUTTON" in
  auto|start|select|cross|circle|square|triangle|l1|l2|l3|r1|r2|r3|up|down|left|right) ;;
  *) echo "unknown button: $BUTTON" >&2; exit 2 ;;
esac

# one run at a time, as two PFS Fuse writers on one disk would corrupt it
exec 9>/run/lock/ps2hdd-boot.lock
flock -n 9 || { echo "another ps2hdd-boot.sh is running" >&2; exit 1; }
# a mount left by an earlier run of this script, or by the PSBBN scripts
if grep -qE ' /tmp/(ps2hdd\.|psbbn-storage)|PSBBN-Definitive-Project/scripts/storage' /proc/mounts; then
  echo "a PFS Fuse mount is still active (see /proc/mounts); unmount it first" >&2
  exit 1
fi

STAMP="$(date +%Y%m%d-%H%M%S)"
BACKUP="$OWNER_HOME/ps2-hdd-backup-$STAMP"
MNT="$(mktemp -d /tmp/ps2hdd.XXXXXX)"
mounted=()
cleanup() {
  local m
  for m in "${mounted[@]}"; do
    sync
    fusermount -u "$m" 2>/dev/null || umount "$m" 2>/dev/null || echo "WARNING: could not unmount $m" >&2
  done
  rmdir "$MNT"/* "$MNT" 2>/dev/null || true
}
trap cleanup EXIT

mount_part() {
  mkdir -p "$MNT/$1"
  "$PFS_FUSE" -o allow_other --partition="$1" "$DISK" "$MNT/$1"
  mounted+=("$MNT/$1")
}

mount_part __sysconf
mount_part __system
CNF="$MNT/__sysconf/osdmenu/OSDMBR.CNF"
LAUNCHER="$MNT/__system/launcher"
[ -f "$CNF" ] || { echo "no __sysconf/osdmenu/OSDMBR.CNF on $DISK" >&2; exit 1; }

mkdir -p "$BACKUP"
cp -p "$CNF" "$BACKUP/OSDMBR.CNF"
ls -la "$LAUNCHER" > "$BACKUP/launcher.ls" 2>&1 || true
[ -f "$LAUNCHER/PS2SYNC.ELF" ] && cp -p "$LAUNCHER/PS2SYNC.ELF" "$BACKUP/PS2SYNC.ELF"
chown -R "$OWNER": "$BACKUP" 2>/dev/null || true
echo "Backup: $BACKUP"
echo "--- boot entries in OSDMBR.CNF:"
grep -E '^boot_' "$CNF" || true
echo "--- __system/launcher:"
cat "$BACKUP/launcher.ls"

[ "$CMD" = inspect ] && exit 0
[ "$CMD" = install ] || { echo "unknown command: $CMD" >&2; exit 2; }
[ -f "$ELF" ] || { echo "no $ELF" >&2; exit 1; }

# The new OSDMBR.CNF: boot_<button>* replaced, everything else kept
NEWCNF="$BACKUP/OSDMBR.CNF.new"
python3 -I - "$BACKUP/OSDMBR.CNF" "$NEWCNF" "$BUTTON" "${NEXT[@]}" -- "${NEXT_ARGS[@]}" <<'PY'
import re, sys
src, dst, button = sys.argv[1], sys.argv[2], sys.argv[3]
rest = sys.argv[4:]
cut = rest.index("--")
nexts, next_args = rest[:cut], rest[cut + 1:]
args = ["-boot"] + ["next=" + n for n in nexts]
if next_args:
    args += ["--"] + next_args
key = "boot_" + button
block = [key + " = hdd0:__system:pfs:launcher/PS2SYNC.ELF\n"]
block += ["%s_arg%d = %s\n" % (key, i + 1, a) for i, a in enumerate(args)]
pat = re.compile(r"^%s(_arg\d*)?\s*=" % re.escape(key))
out, placed = [], False
text = open(src, newline="").read()
eol = "\r\n" if "\r\n" in text else "\n"
if text and not text.endswith("\n"):
    text += eol  # so nothing is glued onto the last line
block = [l.replace("\n", eol) for l in block]
lines = text.splitlines(keepends=True)
for line in lines:
    if pat.match(line):
        if not placed:
            out += block
            placed = True
        continue
    out.append(line)
if not placed:
    # after the last boot_* line, so it sits with the others
    last = max((i for i, l in enumerate(out) if l.startswith("boot_")), default=len(out) - 1)
    out[last + 1:last + 1] = block
open(dst, "w", newline="").write("".join(out))
PY
echo "--- change to OSDMBR.CNF:"
diff -u "$BACKUP/OSDMBR.CNF" "$NEWCNF" || true
echo "--- would copy $ELF ($(stat -c %s "$ELF") B, sha256 $(sha256sum "$ELF" | cut -c1-16)...) to launcher/PS2SYNC.ELF"
if [ "$YES" != 1 ]; then
  echo "Nothing written (add --yes to apply)."
  exit 0
fi
# copy to temp names and then rename, so a failed copy leaves the old files
cp "$ELF" "$LAUNCHER/PS2SYNC.ELF.new"
cp "$NEWCNF" "$CNF.new"
mv -f "$LAUNCHER/PS2SYNC.ELF.new" "$LAUNCHER/PS2SYNC.ELF"
mv -f "$CNF.new" "$CNF"
sync
# unmount and mount again, to read back from the disk and not the FUSE cache
cleanup
mounted=()
MNT="$(mktemp -d /tmp/ps2hdd.XXXXXX)"
mount_part __sysconf
mount_part __system
CNF="$MNT/__sysconf/osdmenu/OSDMBR.CNF"
LAUNCHER="$MNT/__system/launcher"
if ! cmp -s "$ELF" "$LAUNCHER/PS2SYNC.ELF" || ! cmp -s "$NEWCNF" "$CNF"; then
  echo "FAILED: the files read back from $DISK differ from what was written." >&2
  echo "Restore $BACKUP/OSDMBR.CNF to __sysconf/osdmenu/ before booting the PS2." >&2
  exit 1
fi
echo "Installed, and read back OK after remounting."
echo "To undo: put $BACKUP/OSDMBR.CNF back in __sysconf/osdmenu/ and delete launcher/PS2SYNC.ELF"
