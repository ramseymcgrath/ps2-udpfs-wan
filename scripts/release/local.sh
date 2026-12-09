#!/usr/bin/env bash
# Build a full release locally with Docker, the same way CI does.
# Usage: local.sh [version]   (default: git describe)
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION="${1:-$(git -C "$ROOT" describe --tags --always --dirty)}"
run() {
  docker run --rm --platform linux/amd64 -v "$ROOT:/w" -w /w \
    -e HOME=/tmp -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
    "$@"
}
rm -rf "$ROOT/stage" "$ROOT/dist"
"$ROOT/scripts/release/build-udpfsd.sh" "$VERSION"
run ps2max/dev:v20260228 bash scripts/release/build-neutrino.sh
run ghcr.io/ps2homebrew/ps2homebrew:main bash scripts/release/build-nhddl.sh
run ps2max/dev:v20260228 bash scripts/release/package.sh "$VERSION"
