# Troubleshooting

## See what the PS2 is doing

Once its network is up, the PS2 broadcasts its log (the IOP's printf) to UDP
port 18194 on the LAN. That includes ps2sync, NHDDL and Neutrino's network
modules. A v2 server on the same LAN already shows these lines in its log as
`ps2: <ip> ...` (`-nstat-port`, 0 turns it off). A Docker container only gets
them with `network_mode: host`.

To listen from any other machine on the same network:

```sh
python3 -c '
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("", 18194))
while True:
    print(s.recv(2048).decode("latin-1").rstrip(), flush=True)'
```

ps2sync replays the lines it printed before the network came up. Your
router's DHCP log shows whether the PS2 got an address at all.

## What a launch passed

At every launch NHDDL writes `nhddl/launch-args.txt` on the device the game
is on, for network games the server's share. It lists:

- the arguments passed to Neutrino (the key is hidden), and how many of the
  256 bytes the PS2 kernel allows they use
- the ISO and memory card paths, which go in `nhddl-launch.toml` instead
- which memory card the game used, and why, when it fell back to the shared
  card
- how many cheat codes were applied, or why none were
- which UDPFS entry answered and why other entries failed

## Common messages

| Message | Meaning / fix |
|---|---|
| stuck at `Getting a PS2 address with DHCP` with no lease in the router log | cable / bridge not linked, or the bridge is still joining Wi-Fi |
| `dns: <name> not resolved` | the DHCP lease has no DNS server, or the name is wrong. Set `udpfs_dns` or use an address |
| `UDPFS: using <entry>` | This entry answered and was selected. Later entries were skipped. |
| `UDPFS: <entry>: no answer` | Check that the server is running, the port is correct, and the key matches. For remote access, forward UDP 62977 or your configured data port. |
| `UDPFS: <entry>: lookup failed (<code>)` | Check the host name and DNS server from DHCP or `udpfs_dns`. |
| `UDPFS: no server answered` | Check each entry's reason in the preceding messages. Use the LAN address first when you access the same server at home and away. |
| `udprdma: waiting for server` / `Nothing changed. Is ps2-udpfs-v2 up` | Check the server and the UDP data port. For ps2sync, also check that `NEUTRINO-V2/MANIFEST.*` exists. |
| server log `ignored HELLO ...: not signed` | the PS2 has no key, or the server's keys file doesn't list it |
| server log `new device ..., and the shared key's N device(s) are taken` | `-max-devices` is reached. Raise it, or delete a line from the devices file, and restart |
| server log `N refused HELLOs from ...: ignoring it for 10m` | too many failed sign-ins from that address. Fix the key, then wait or restart the server |
| a save or NHDDL setting fails with a permission error | the folder is not in `-writable` |
| server log `wrong key for device` | `udpfs_key` doesn't match the keys file line for that MAC |
| `unsigned manifest is refused` / `MANIFEST.sig does not match` | run `mkmanifest.sh ... --keys` again after changing NEUTRINO-V2 |
| `manifest serial ... is older than ... (replayed?)` | the server's manifest has a lower serial than the PS2 already has. Re-run mkmanifest (serials always grow) |
| `manifest sha256 mismatch` | a file changed while it was being read. Run mkmanifest again. The server reopens files that were replaced on disk |
| `UDPFS: <entry>: bad entry` | Use an IPv4 address or host name with an optional port. If all entries are malformed, UDPFS falls back to broadcast discovery. |
| `UDPFS: ignoring <count> extra server entries` | Only the first four nonempty entries are considered. |
| a game folder symlinked in from another drive is missing or won't open | symlinks can't leave `-fsroot` by default. Bind-mount the folder instead, or start the server with `-follow-symlinks` |
| a v1 console outside the LAN gets no answer, server logs `ignoring <ip>: v1 serves local network clients only` | v1 only answers local addresses. Use `-v2` (or `-v1-allow-public` if you really need v1) |
| a game stops on a black screen right after launch, and the server logs no new session | the launch arguments may be over 256 bytes. Check the byte count in `nhddl/launch-args.txt` and shorten or remove extra arguments in the game's options |
| cheats do nothing in a game | check the cheats line in `nhddl/launch-args.txt`. Codes only work on the release they were written for: a cheat file for v1.03 doesn't work on v3.00 of the same game ID |
| a game saves to the shared card instead of its own | the memory card line in `nhddl/launch-args.txt` says why. Make the card by copying the shared card to `VMC/<game ID>_0.bin`, or run the server with `-vmc-template` |
| a game boots from USB or HDD but not from udpfs | it may be short on IOP RAM for the 768 KiB read-ahead. Add `cfg: udpfs-ra0` to its `nhddl/<ISO name>.yaml` |

## Server

- Run with `-verbose` for per-request logs.
- The share must be readable (and writable, for VMC saves) by the server user.
  The Docker image runs as uid 1000.
- With `-keys`, `-v2` is required (v1 has no authentication).
- On Linux and macOS, `kill -USR1 <pid>` logs the session counters. Windows
  logs them at shutdown only.

## Getting help

When reporting a problem, include:
- the PS2's log from the listener above
- the server log around the same time
- your `nhddl.yaml` with the key removed
- how the PS2 is connected (cable, bridge, router)
