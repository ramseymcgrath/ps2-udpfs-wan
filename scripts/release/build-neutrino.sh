#!/usr/bin/env bash
# Run in ps2max/dev: build Neutrino (loader, all IOP modules) and ps2sync.elf,
# and stage them in stage/ps2/.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
STAGE="$ROOT/stage/ps2"
cd "$ROOT/neutrino"
make clean
make all copy
rm -rf "$STAGE/neutrino/modules" "$STAGE/neutrino/config"
mkdir -p "$STAGE/neutrino"
cp ee/loader/neutrino.elf ee/loader/version.txt "$STAGE/neutrino/"
cp -R ee/loader/modules ee/loader/config "$STAGE/neutrino/"
rm -f "$STAGE/neutrino/config"/pcsx2*
# The driver for PS1 games goes on the server, under the name POPStarter loads
mkdir -p "$STAGE/POPS/POPSTARTER"
cp iop/pops/irx/udpfs_pops.irx "$STAGE/POPS/POPSTARTER/usbd.irx"

# ps2sync embeds its own copies of the network modules. Its dev9 is built without
# shutdown, so this has to run after the copy above.
REV="$(git -C "$ROOT" rev-parse --short HEAD)"
mkdir -p ps2sync/irx
make -C iop/dev9 clean all DEV9_NO_SHUTDOWN=1
cp iop/dev9/irx/dev9_ns.irx ps2sync/irx/
make -C iop/smap clean all
cp iop/smap/irx/smap.irx ps2sync/irx/
make -C iop/ministack clean all
cp iop/ministack/irx/ministack.irx ps2sync/irx/
make -C iop/udpfs clean all UDPFS_IOMAN=1
cp iop/udpfs/irx/udpfs_ioman.irx ps2sync/irx/
for m in iomanX fileXio sio2man padman bdm bdmfs_fatfs ata_bd; do
  cp "$PS2SDK/iop/irx/$m.irx" ps2sync/irx/
done
make -C ps2sync clean all REV="$REV"
cp ps2sync/ps2sync.elf "$STAGE/"
# The copy NHDDL offers to install as the boot program (nhddl/src/syncprogram.c)
cp ps2sync/ps2sync.elf "$STAGE/neutrino/ps2sync-boot.elf"
