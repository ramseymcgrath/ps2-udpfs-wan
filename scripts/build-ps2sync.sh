#!/usr/bin/env bash
# Run ON the server: build ps2sync.elf (neutrino/ps2sync) with every IRX it embeds.
# Neutrino modules built from this checkout: dev9_ns, smap, ministack, udpfs_ioman (v2).
# ps2sdk modules from the image: iomanX fileXio sio2man padman bdm bdmfs_fatfs ata_bd.
# Fails on any compiler warning (-Werror in the module and ps2sync builds).
# Usage: build-ps2sync.sh [--install]   (--install copies the ELF into NEUTRINO-V2/)
set -euo pipefail
SRC="${PS2_SRC:-$HOME/ps2-netplay/neutrino}"
SHARE="${PS2SYNC_SHARE:-}"
IMAGE="ps2max/dev:v20260228"
REV="$(git -C "$SRC" rev-parse --short HEAD)$(git -C "$SRC" diff --quiet HEAD -- ps2sync iop || echo -dirty)"
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -e REV="$REV" -v "$SRC:/src" -w /src "$IMAGE" sh -euc '
  LOG=/tmp/build.log
  : > $LOG
  mkdir -p ps2sync/irx
  make -C iop/dev9 clean all DEV9_NO_SHUTDOWN=1 >>$LOG 2>&1
  cp iop/dev9/irx/dev9_ns.irx ps2sync/irx/
  make -C iop/smap clean all >>$LOG 2>&1
  cp iop/smap/irx/smap.irx ps2sync/irx/
  make -C iop/ministack clean all >>$LOG 2>&1
  cp iop/ministack/irx/ministack.irx ps2sync/irx/
  make -C iop/udpfs clean all UDPFS_IOMAN=1 >>$LOG 2>&1
  cp iop/udpfs/irx/udpfs_ioman.irx ps2sync/irx/
  for m in iomanX fileXio sio2man padman bdm bdmfs_fatfs ata_bd; do
    cp "$PS2SDK/iop/irx/$m.irx" ps2sync/irx/
  done
  make -C ps2sync clean all REV="$REV" >>$LOG 2>&1 || { cat $LOG; exit 1; }
  if grep -n "warning:" $LOG; then echo "BUILD HAS WARNINGS"; exit 1; fi
  echo "0 warnings"
'
cd "$SRC/ps2sync"
echo "neutrino checkout: $(git -C "$SRC" rev-parse --short HEAD)"
ls -l ps2sync.elf
sha256sum ps2sync.elf irx/*.irx
if [ "${1:-}" = "--install" ]; then
  [ -n "$SHARE" ] || { echo "set PS2SYNC_SHARE to the NEUTRINO-V2 dir" >&2; exit 1; }
  cp ps2sync.elf "$SHARE/ps2sync.elf"
  sha256sum "$SHARE/ps2sync.elf"
fi
