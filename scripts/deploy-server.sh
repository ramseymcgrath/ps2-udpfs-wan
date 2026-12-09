#!/usr/bin/env bash
# Sync the tree to the server and build the v2 server image there, tagged with
# the udpfsd git short sha. Prints the tag.
#
# This does NOT touch your compose file. After a new build, bump the
# image tag on the ps2-udpfs-v2 service by hand (one-line change), then
#   docker compose up -d ps2-udpfs-v2
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST="${PS2_HOST:?set PS2_HOST=user@build-server}"
bash "$ROOT/scripts/sync.sh"
TAG=$(ssh "$HOST" 'git -C ~/ps2-netplay/udpfsd rev-parse --short HEAD')
ssh "$HOST" "cd ~/ps2-netplay/udpfsd && docker build --build-arg VERSION=$TAG -t ps2-udpfsd-v2:$TAG ."
echo "image: ps2-udpfsd-v2:$TAG"
