#!/usr/bin/env bash
# Run ON the server: vet, test and build udpfsd in golang:1.26.
#   default:  cgo build with libchdr-dev installed in the container (CHD support).
#             Container runs as root for apt; output is chowned back to the invoking user.
#   CGO=0:    pure-Go build only (CHD stubbed). vet/test are skipped because the
#             upstream chd_test.go is not build-tagged and fails without cgo.
set -euo pipefail
SRC="${UDPFSD_SRC:-$HOME/ps2-netplay/udpfsd}"
CGO="${CGO:-1}"
IMAGE="golang:1.26"
UIDGID="$(id -u):$(id -g)"
if [ "$CGO" = "1" ]; then
  OUT="udpfsd"
  docker run --rm -e GOFLAGS=-buildvcs=false -e GOCACHE=/tmp/gocache -e UIDGID="$UIDGID" \
    -v "$SRC:/src" -w /src "$IMAGE" \
    sh -c 'apt-get update -qq && apt-get install -y -qq libchdr-dev gcc >/dev/null && CGO_ENABLED=1 go vet ./... && CGO_ENABLED=1 go test ./... && CGO_ENABLED=1 go build -o udpfsd ./cmd/udpfsd; rc=$?; chown -R "$UIDGID" /src; exit $rc'
else
  OUT="udpfsd-nocgo"
  docker run --rm --user "$UIDGID" -e CGO_ENABLED=0 -e GOFLAGS=-buildvcs=false -e GOCACHE=/tmp/gocache -e HOME=/tmp \
    -v "$SRC:/src" -w /src "$IMAGE" go build -o udpfsd-nocgo ./cmd/udpfsd
fi
sha256sum "$SRC/$OUT"
