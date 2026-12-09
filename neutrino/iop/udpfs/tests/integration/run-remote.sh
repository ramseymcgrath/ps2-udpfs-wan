#!/usr/bin/env bash
# From the Mac: sync, then run run.sh on the build server in a golang
# container (its own network namespace: loopback ports never touch the
# deployed udpfsd containers). Usage: run-remote.sh [v2harness|v2harness-asan]
# Task 11: ONLY=fhi runs only the fhi read-path tests (11a-d); FHB=fhiharness-asan,
# FHI_RA=<KiB> overrides the ring, FHI_SWEEP="512 768" adds info runs.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../../.." && pwd)"
HOST="${PS2_HOST:-user@build-server}"
bash "$ROOT/scripts/sync.sh"
ssh "$HOST" "mkdir -p ~/ps2-netplay/.gocache && docker run --rm --user \$(id -u):\$(id -g) -e HOME=/tmp \
  -e GOPATH=/cache/go -e GOCACHE=/cache/build -e ASAN_OPTIONS=verify_asan_link_order=0 -e EXTRA=${EXTRA:-0} -e ONLY=${ONLY:-} -e FHI_RA=${FHI_RA:-} -e FHI_SWEEP=\"${FHI_SWEEP:-}\" -e FHB=${FHB:-} \
  -v ~/ps2-netplay:/w -v ~/ps2-netplay/.gocache:/cache golang:1.26 \
  bash /w/neutrino/iop/udpfs/tests/integration/run.sh /w/udpfsd ${1:-v2harness}"
