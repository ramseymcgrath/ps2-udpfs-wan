#!/usr/bin/env bash
# Run ON the server: build the IOP modules this fork changes, print artifact hashes.
# Only modules are rebuilt; neutrino.elf stays the official v1.8.0-61-g7be8de2 release
# (fork base 7be8de2; unmodified module builds are byte-identical to that release).
# A full `make all` fails in iop/imgdrv (iopfixup SIGILL) on this host, which we don't need.
set -euo pipefail
SRC="${PS2_SRC:-$HOME/ps2-netplay/neutrino}"
IMAGE="ps2max/dev:v20260228"
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$SRC:/src" -w /src "$IMAGE" sh -euc '
  make -C iop/ministack clean all
  mkdir -p out
  cp iop/ministack/irx/ministack.irx out/
  # each udpfs variant clean wipes irx/, so copy each result out before the next
  for v in UDPFS_FHI:udpfs_fhi UDPFS_IOMAN:udpfs_ioman UDPFS_BD:udpfs_bd; do
    make -C iop/udpfs clean all "${v%%:*}=1"
    cp "iop/udpfs/irx/${v#*:}.irx" out/
  done
'
cd "$SRC"
echo "neutrino checkout: $(git rev-parse --short HEAD)"
sha256sum out/*.irx
