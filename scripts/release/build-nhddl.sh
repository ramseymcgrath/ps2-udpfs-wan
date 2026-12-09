#!/usr/bin/env bash
# Run in ghcr.io/ps2homebrew/ps2homebrew: build NHDDL with the v2 smap,
# ministack and udpfs modules from neutrino/iop, staged as nhddl-v2.elf.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
STAGE="$ROOT/stage/ps2/neutrino"
cd "$ROOT/nhddl"
rm -rf build
cmake -B build -DNEUTRINO_IOP_DIR="$ROOT/neutrino/iop"
cmake --build build
mkdir -p "$STAGE"
cp build/nhddl.elf "$STAGE/nhddl-v2.elf"
