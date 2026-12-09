#!/usr/bin/env bash
# Interop test: ministack's DHCP messages against dnsmasq, in Docker.
# Creates a private bridge network, starts dnsmasq on it, builds and runs
# dhcp_probe in a second container, then removes everything it created.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MS="$(cd "$HERE/../.." && pwd)"
NET="ministack-dhcp-test-$$"
SRV="ministack-dnsmasq-$$"
IMG="alpine:3.21"

cleanup() {
  docker rm -f "$SRV" >/dev/null 2>&1 || true
  docker network rm "$NET" >/dev/null 2>&1 || true
}
trap cleanup EXIT

docker network create --subnet 10.77.0.0/24 --gateway 10.77.0.1 "$NET" >/dev/null
# dnsmasq unicasts replies to the offered address and our MAC (flags = 0),
# which dhcp_probe reads from a raw socket the way ministack would.
docker run -d --name "$SRV" --network "$NET" --ip 10.77.0.2 --cap-add NET_ADMIN "$IMG" \
  sh -c 'apk add -q --no-cache dnsmasq && exec dnsmasq -d --port=0 --log-dhcp --dhcp-authoritative \
           --dhcp-range=10.77.0.100,10.77.0.150,255.255.255.0,12h --dhcp-option=3,10.77.0.1' >/dev/null

# wait for dnsmasq to be up
for _ in $(seq 1 60); do
  docker logs "$SRV" 2>&1 | grep -q 'DHCP, IP range' && break
  sleep 0.5
done

rc=0
docker run --rm --network "$NET" --cap-add NET_RAW --cap-add NET_ADMIN \
  -v "$MS:/ms:ro" "$IMG" sh -euc '
    apk add -q --no-cache gcc musl-dev linux-headers >/dev/null
    gcc -Wall -Wextra -Werror -std=c99 -I/ms/include -o /tmp/dhcp_probe \
      /ms/tests/dnsmasq/dhcp_probe.c /ms/src/dhcp_proto.c
    /tmp/dhcp_probe eth0' || rc=$?
echo "--- dnsmasq log"
docker logs "$SRV" 2>&1 | grep -E 'DHCP|dnsmasq' || true
exit $rc
