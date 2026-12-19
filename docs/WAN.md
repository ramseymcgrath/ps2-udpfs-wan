# Playing over the internet

## 1. Keys

Without keys, anyone who can reach the port can read and write your share.
Always use a key file when the server is reachable from the internet.

```sh
udpfsd -genkey            # prints 32 hex digits
```

Keys file, one device per line (see `keys.example`, in `server/` in a release
and `examples/` in the repo):

```
# <PS2 network adapter MAC>  <key>
00:04:1f:aa:bb:cc  0123456789abcdef0123456789abcdef
# "*" = a key any device may use
*                  fedcba9876543210fedcba9876543210
```

The MAC is the PS2's network adapter address, shown in your router's DHCP
list. Start the server with the file:

```sh
udpfsd -v2 -fsroot /path/to/games -keys /path/to/keys
```

`-keys` needs `-v2`: the server refuses to start without it, since v1 has no
key check. With keys set, the server silently ignores unsigned or unknown
clients and logs `ignored HELLO from ...: not signed`.

### Limiting the damage of a leaked key

- `-writable VMC,nhddl`: clients can only create, change or delete files in
  those folders. Use it on any server reachable from the internet.
- Failed sign-ins: after 10 refused attempts from one IP address within a
  minute, the address is ignored for 10 minutes (`-auth-fail-limit`,
  `-auth-lockout`). An address with a live session is never ignored. A PS2
  with a wrong key locks itself out the same way, and the server log says so.
- `-max-devices N -devices-file /path/devices`: with a shared (`*`) key, the
  key works for the first N consoles that connect with it. The server
  remembers their MAC addresses in the file. Any other console is then
  refused, even with the right key. Delete a line to forget a console.
  Without `-devices-file`, they are forgotten at restart.

## 2. Port forward

Forward **UDP 62977** from your router to the server. That one port carries
the HELLO and the data. The discovery port 62976 is only for LAN broadcast.

To see a remote console's statistics (the `ps2.client.*` metrics) and its
`udprdma:` event lines, also forward **UDP 18194** (`-nstat-port`). The PS2
sends its NSTAT line every 5 s by unicast to the server it is connected to,
always on port 18194. Without this forward the game still works, the server
just gets no `ps2.client.*` metrics for that session.

## 3. A name (optional, recommended)

Point a DNS name at your public IP (for example an A record or dynamic DNS):
`ps2.example.com -> 203.0.113.7`. The PS2 looks the name up at every launch,
so a changed home IP is picked up at the next boot.

Put the server's LAN address first and its public name second in
`udpfs_server`. At home the PS2 connects to the LAN address. Away from
home it tries the public name when the LAN address gives no answer.

## 4. PS2 config

`neutrino/nhddl.yaml`:

```yaml
mode: udpfs
udpfs_ip: dhcp
udpfs_server: 192.168.1.10, ps2.example.com:62977
udpfs_key: 0123456789abcdef0123456789abcdef
```

The list can contain up to four entries. Each can be an IPv4 address or
host name with an optional port. The default port is 62977. Earlier entries
get three seconds to answer the HELLO. The last entry gets the usual 15
seconds. NHDDL and ps2sync show which entry answered and why earlier
attempts failed.

**Note:** the server's HELLO reply is not signed. On another network that
uses the same private subnet, any host at your LAN address answers and is
trusted. Put the LAN address first only if you accept that risk on other
networks. Otherwise put the public name first.

### A PS2 that boots an older ps2sync

ps2sync and NHDDL builds from before the list can't read one. They take
the whole value as a single entry, fail to parse it and fall back to
broadcast. A boot-time ps2sync installed with `scripts/ps2hdd-boot.sh` is
one of these, since syncs don't replace it. Leave `udpfs_server` as a
single entry for it, and put the list in `udpfs_servers`:

```yaml
udpfs_servers: 192.168.1.10, ps2.example.com:62977
udpfs_server: ps2.example.com:62977   # for older builds
```

Newer NHDDL and ps2sync builds use `udpfs_servers` when it is set,
wherever it is in the file. Older builds don't know the setting and read
only `udpfs_server`.

Neutrino takes one server. NHDDL passes it the entry that answered, and a
list given to Neutrino directly (`-server=` or `server=` in its config) uses
only its first entry.

With a static address, also set `udpfs_mask`, `udpfs_gw` (your router) and,
for a host name, `udpfs_dns`.

## How the in-game connection works

NHDDL passes the selected server, the key and the PS2's address to Neutrino. Neutrino
looks the name up and connects before the game boots, then gives the in-game
modules the resolved address and the DHCP lease as a fixed address. No DHCP
or DNS is needed while the game runs, so the in-game network stack is the
small `ministack_lite.irx`. The full `ministack.irx` is used only when that
handover is not possible, and Neutrino logs which one it loaded. A lost
connection is resumed: the session survives the PS2's address or NAT
mapping changing.

## Tuning

The defaults suit a home connection. Server flags for difficult links:

| Flag | Default | Meaning |
|---|---|---|
| `-wan-max-payload` | 1280 | data bytes per packet for clients at a public address (LAN clients get 1408). 1280 keeps every packet under a 1420-byte tunnel MTU such as WireGuard's, so it is never split into IP fragments. The PS2 probes 1408, 1280 and 1152, so udpfsd refuses to start with a value from 1 to 1151 |
| `-max-burst` | 8 | DATA packets sent back to back (the PS2 adapter's receive buffer holds about 12) |
| `-queued-replies` | 8 | replies in flight per session |
| `-dead-peer` | 1m | time without progress before a client counts as gone (its session is kept for resume) |
| `-peer-timeout` | 1h | idle time before a session and its open files are dropped (at least 10m with `-v2`) |

Each of these flags also has an environment variable: the name in upper case,
with `_` for `-` (`MAX_BURST`, `PEER_TIMEOUT`, ...). Run `udpfsd -h` for every flag.

On the PS2, `udpfs_fhi` keeps more reads in flight on a link with a long
round trip. It sizes the read-ahead start window and the number of direct
reads from the smoothed RTT, for about 5 MB/s. At 50 ms that is 8 read-ahead
slots of 64 KiB and 6 direct reads. Up to 13 ms it stays at 2 and 2, as on
the LAN. To try other values without a rebuild, add `rawin=<slots>` and
`ddepth=<n>` to the `udpfs_fhi.irx` args in `bsd-udpfs*.toml` (0 = from the
RTT). The ring size (`ra=`) and the transport's 16 request slots still cap
both. The NSTAT keys `rawin` and `ddepth` show the values in use.
