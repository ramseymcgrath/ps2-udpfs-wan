#!/usr/bin/env bash
# Rsync the two forks and scripts/ to the build server.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST="${PS2_HOST:?set PS2_HOST=user@build-server}"
ssh "$HOST" 'mkdir -p ~/ps2-netplay'
# .git is included: neutrino's Makefile uses git describe; udpfsd Makefile too.
for d in neutrino udpfsd scripts nhddl; do
  rsync -az --delete --exclude '/build/' --exclude '/udpfsd' --exclude '/udpfsd-nocgo' "$ROOT/$d/" "$HOST:ps2-netplay/$d/"
done
