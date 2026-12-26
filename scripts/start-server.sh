#!/bin/sh
# Start the server for a home network. Ships next to udpfsd in the server zip.
# Usage: ./start-server.sh [games folder]   (default: games, next to this script)
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
games="${1:-$here/games}"
[ -x "$here/udpfsd" ] || chmod +x "$here/udpfsd"
mkdir -p "$games/DVD" "$games/CD" "$games/ART" "$games/VMC" "$games/nhddl"
echo "Games folder: $games"
echo "Put PS2 games in DVD or CD. Press Ctrl+C to stop the server."
echo
exec "$here/udpfsd" -v2 -fsroot "$games" -writable 'VMC,nhddl,POPS/*/*.VMC'
