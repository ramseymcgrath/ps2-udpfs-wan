# Troubleshooting

If this is your first try, start with
[If it doesn't work](QUICKSTART.md#if-it-doesnt-work) in the quick start. This
page has the other problems, the messages of the PS2 and the server, and how to
read their logs.

A message can be in one of these places:
- **On the PS2's screen,** while NHDDL starts or ps2sync runs. NHDDL closes about
  10 seconds after an error.
- **In the server's window,** or in `docker compose logs`.
- **In the PS2's log,** which goes out over the network. See
  [Read the PS2's log](#read-the-ps2s-log).

## The server doesn't start

| Last lines of the log | What to do |
|---|---|
| `bind: address already in use` (Windows words it differently) | A server is already running, maybe in another window or in Docker. Stop it first |
| `-keys needs the v2 protocol` | Add `-v2` |
| `keys: ... line 1: want "<mac> <key>"` or `is not a 6-byte MAC address` | The keys file has a mistake in that line. If line 1 looks right, save the file as UTF-8 without BOM |
| `At least one of -fsroot or -bdpath is required` | Give the server your games folder with `-fsroot` |

## The PS2 can't find or reach the server

| Message | What to do |
|---|---|
| `PS2 192.168.3.5 (no lease, fallback)` (ps2sync's log) | The PS2 got no address from the router within 15 seconds. Check the cable, and that the router's DHCP list shows the PS2. A Wi-Fi bridge can take 20 to 40 seconds to connect after power-on, so try again |
| `UDPFS: using <entry>` | Not an error. This entry of `udpfs_server` answered, so later ones were skipped |
| `UDPFS: <entry>: no answer` | Check that the server is running and the address and port are right. A wrong or missing key looks the same on the PS2, so check the server's log too |
| `UDPFS: <entry>: lookup failed (<code>)` | The name is wrong, or the DNS server doesn't know it. Set `udpfs_dns` or use an address |
| `UDPFS: <entry>: bad entry` | Use an IPv4 address or a host name, with `:port` at the end if you need one. When no entry is valid, the PS2 looks for a server on the local network |
| `UDPFS: ignoring <n> extra server entries` | Only the first four entries of a list are used |
| `UDPFS: no server answered` | The messages before it have the reason for each entry |
| `dns: ... not resolved` or `dns: no DNS server` (PS2 log) | The DNS server didn't answer, or DHCP gave none. Set `udpfs_dns` |
| `udprdma: waiting for server` (PS2 log) | The connection is down and the PS2 keeps trying. Check that the server is running |
| `Server can't be reached` | The server didn't answer. In NHDDL, network games turn amber and don't start until it is back |

A server that runs without `-v2`, or an upstream udpfsd or `udpfs_server.py`,
doesn't work with this NHDDL. Its log then shows no `new session` line.

### Over the internet

If it works at home but not from outside, check these in order:
1. The server's log. The port forward works if there is a `new session` or
   `ignored HELLO` line from a public address. For `ignored HELLO`, see
   [Messages about keys](#messages-about-keys).
2. The port forward: **UDP** (not TCP) 62977, to the server's current address.
3. Your public address. Compare the one on the router's status page with the one a
   "what is my IP" website shows. If they differ, your provider shares it between
   customers, and you need another way in, such as a VPN.
4. The name. It has to point at your current public address.

### Messages about keys

These are in the server's log, on lines with `ignored HELLO`. The server writes
at most one of them every 10 seconds.

| Message | What to do |
|---|---|
| `why="not signed"` | The PS2 has no key. Set `udpfs_key` in `nhddl.yaml` |
| `why="unknown device <mac>"` | The keys file has no line for this PS2. Add the MAC address from the message, or a `*` line |
| `why="wrong key for device <mac>"` | `udpfs_key` isn't the key in the keys file for this PS2 |
| `why="new device <mac>, and the shared key's <n> device(s) are taken"` | `-max-devices` is reached. Raise it, or delete a line from the devices file, and restart the server |
| `address locked out after refused HELLOs` | Too many failed attempts from this address. Fix the key on the PS2. It can connect again at once |

## The game list

| Problem | What to do |
|---|---|
| Games are missing | NHDDL lists `.iso` files on a drive, and also `.zso`, `.cso` and `.chd` files on the server. It looks at most 5 folders deep. `.chd` needs the [Docker build](CONFIG.md#docker) |
| A folder linked from another drive is missing or doesn't open | The server doesn't follow symlinks out of the games folder. Bind-mount the folder instead, or start the server with `-follow-symlinks` |
| `Couldn't find neutrino.elf` | Copy the whole `neutrino` folder to the PS2 again |
| `nhddl.yaml` seems to be ignored | Your launcher may pass NHDDL an argument that starts with `-`. NHDDL then doesn't read the file |

## A game doesn't start or run well

NHDDL writes `nhddl/launch-args.txt` at every launch, on the device the game is
on. For network games, that is your games folder on the server. Look there
first. It has:
- the arguments for Neutrino, without the key, and how many of the 16 arguments
  and 256 bytes the PS2 allows they use
- the memory card the game used, and why, when it isn't the game's own
- how many cheat codes were used, or why none were
- the server entry that answered, and why others failed
- the game and memory card paths

| Problem | What to do |
|---|---|
| Black screen right after launch, and no `new session` line in the server's log | Check the counts in `launch-args.txt`. If there are more than 16 arguments or 256 bytes, remove or shorten extra arguments in the game's options |
| Black screen in one game only | Try "Compatibility modes" in the game's options |
| A game starts from USB or HDD, but not from the server | It may run out of memory for the read-ahead buffer. Add the line `cfg: udpfs-ra0` to `nhddl/<ISO name>.yaml`. NHDDL doesn't apply cheats to a game with a `cfg` line |
| Videos stutter | Use a cable in place of Wi-Fi. Over the internet, check the server's upload speed (see [WAN.md](WAN.md)) |
| Cheats do nothing | See [If cheats do nothing](CHEATS.md#if-cheats-do-nothing) |

## Saves and settings

| Problem | What to do |
|---|---|
| Server log: `refusing to open for writing: not in a writable folder` | Add the folder to `-writable` |
| Server log: `open failed` with `permission denied` | The user the server runs as can't read or write the file. The Docker image runs as user ID 1000 |
| A game saves to the shared card instead of its own | The memory card line in `launch-args.txt` says why. Run the server with `-vmc-template`, or [make the card yourself](MEMORY-CARDS.md#make-the-cards-yourself) |
| Server log: `vmc: can't make the card: template unreadable` | The file from `-vmc-template` isn't in `VMC` |
| NHDDL: `Couldn't sync these saves` | Nothing was replaced. NHDDL tries again at the next start |
| NHDDL: `The server is still reading its memory cards` | The server reads all cards when it starts. Start NHDDL again a bit later |

## PS1 games

| Message | What to do |
|---|---|
| Select doesn't show "PS1" | The server needs `POPS/POPSTARTER.ELF`, with this exact name |
| `No .VCD files in the server's POPS folder` | Put the games there, with `.VCD` in upper case |
| `This game needs a PS2 memory card in either slot` | Plug in a PS2 card. A PS1 card doesn't work |
| `Can't write to the memory card` | The card needs 200 KB free |
| `Can't read ... from the server` | That file is missing in `POPS/POPSTARTER/`. See [PS1.md](PS1.md) for the names |

## ps2sync

| Message | What to do |
|---|---|
| `Update skipped` | SELECT was held, or ps2sync runs at power-on without a key. Set `udpfs_key` |
| `Server can't be reached` | See [above](#the-ps2-cant-find-or-reach-the-server). At power-on, the files that are on the drive start anyway |
| `Update failed` | Nothing was changed. The lines above it have the reason, and the full log is in the PS2's log |
| `Nothing changed. Is the server up, and is NEUTRINO-V2/MANIFEST.* there?` | The server didn't answer, or `mkmanifest.sh` hasn't been run |
| `an unsigned manifest is refused` or `MANIFEST.sig does not match` | Run `mkmanifest.sh` again with `--keys`. It has to use the key this PS2 has, see [PS2SYNC.md](PS2SYNC.md#keys) |
| `manifest serial ... is older than ...` | The server has an older set of files than this PS2 last got. Run `mkmanifest.sh` again. The serial goes up each time |
| `manifest sha256 mismatch` | The manifest changed while it was read. Run `mkmanifest.sh` again |

## Read the PS2's log

Once its network is up, the PS2 sends its log to UDP port 18194 on the local
network. It has the messages of ps2sync, NHDDL and Neutrino's network modules.
The server's log shows them as `ps2: <ip> ...`, but only for a PS2 that is
connected to it. In Docker this needs `network_mode: host`.

For a PS2 that doesn't connect, listen on a computer on the same network. This
needs Python 3. Save this as `ps2log.py` and run `python3 ps2log.py` (on
Windows, `py ps2log.py`):

```python
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("", 18194))
while True:
    print(s.recv(2048).decode("latin-1").rstrip(), flush=True)
```

Allow it in the firewall if you are asked. If it says the address is in use, run
it on a computer without a server. ps2sync repeats the lines from before
the network came up. If nothing shows up at all, check in your
router's DHCP list that the PS2 got an address.

## Read the server's log

- `-verbose` logs every request.
- On Linux and macOS, `kill -USR1 <pid>` logs the session counters. On Windows,
  the server only logs them when it stops.

## Getting help

Open an [issue](https://github.com/ramseymcgrath/ps2-udpfs-wan/issues) with:
- what you did and what the PS2 shows
- your PS2 model, and how it is connected (cable, bridge, router)
- the versions of the two zips
- your `nhddl.yaml` with the key removed
- the server's log and the PS2's log from the same time. They contain IP
  addresses, so replace your public one.
