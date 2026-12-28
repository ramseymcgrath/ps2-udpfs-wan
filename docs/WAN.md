# Playing over the internet

This guide lets a PS2 in another house play games from your server. Do the
[quick start](QUICKSTART.md) first, and make sure games run at home.

You need:
- a router at the server's side where you can add a port forward
- a public IPv4 address there. Some providers share one address between
  customers (CGNAT), and then a port forward does nothing. You have your own if
  the internet address on your router's status page is the one a "what is my
  IP" website shows.
- about 18 Mbit/s of upload speed at the server, since games expect to read
  about 2.2 MB/s. Below that, videos stutter and loading takes longer.

## 1. Keys

Without keys, the server only answers private, loopback, link-local and
`100.64.0.0/10` addresses unless you set `-v2-allow-public`. Always use a key
file when the server is reachable from the internet.

### Make a key

Open a terminal in the folder with `udpfsd`. On Windows, open the folder in
File Explorer, type `cmd` in the address bar and press Enter. Then run:

```sh
./udpfsd -genkey        # Windows: udpfsd.exe -genkey
```

It prints a key of 32 letters and digits. Make a text file named `keys.txt`
next to `udpfsd`, with this one line and your own key:

```
*  0123456789abcdef0123456789abcdef
```

A `*` line is a key any PS2 can use, which is the easy choice for one or two
consoles. To give each console its own key, put its network adapter's MAC
address in place of the `*`, one console per line:

```
# <network adapter MAC>  <key>
00:04:1f:aa:bb:cc  0123456789abcdef0123456789abcdef
00:04:1f:dd:ee:ff  fedcba9876543210fedcba9876543210
```

Your router's DHCP list usually shows the MAC address. If the server refuses
the PS2 anyway, its log says `unknown device` with the MAC the PS2 sent: use
that one. If [ps2sync](PS2SYNC.md#keys) updates several consoles from this
server, they all need the same key.

Save the file as plain UTF-8, not as "UTF-8 with BOM". The server doesn't start
if the file has a BOM.

### Start the server with the key

If the server is already running, stop it first.

**Windows:** open `start-server.bat` in Notepad. Find the line that starts with
`"%~dp0udpfsd.exe"` and add this to the end of it, after a space:

```
-keys "%~dp0keys.txt"
```

Save it and start it as before. A new release has a new `start-server.bat`, so
add this again after an update.

**Linux and macOS:**

```sh
KEYS=keys.txt sh start-server.sh /path/to/games
```

**With Docker,** the example Compose file already sets `KEYS`. Put the keys in
`keys/devices` next to it.

**Without the script:**

```sh
./udpfsd -v2 -fsroot /path/to/games -writable 'VMC,nhddl,POPS/*/*.VMC' -keys keys.txt
```

`-keys` needs `-v2`. The server doesn't start with `-keys` alone.

Check that one of the first log lines says `keys required`. From now on, PS2s
at home need the key too.

## 2. Port forward

On your router, forward **UDP 62977** to the computer the server runs on. Give
that computer a fixed address in the router first (a DHCP reservation), so the
forward keeps working. The computer's firewall has to allow it too, see the
[quick start](QUICKSTART.md#2-start-the-server).

That is the only port the PS2 needs from outside. Don't forward 62976, which
finds the server on the local network.

## 3. A name (optional)

The public address of a home connection can change. A dynamic DNS service gives
you a name that follows it, such as `ps2.example.com` for `203.0.113.7`. Many
routers can keep the name up to date. The PS2 looks the name up at every launch.

## 4. PS2 config

Add the server and the key to `neutrino/nhddl.yaml` on the PS2's drive:

```yaml
mode: udpfs
udpfs_ip: dhcp
udpfs_server: 192.168.1.10, ps2.example.com
udpfs_key: 0123456789abcdef0123456789abcdef
```

`udpfs_server` takes up to four addresses or names, separated by commas. The
PS2 tries them in order and uses the first one that answers, so this file works
at home and away:
- `192.168.1.10` is the server's address at home.
- `ps2.example.com` is its public name, or your public IP address.

Add `:port` to an entry if you forwarded another port, for example
`ps2.example.com:50000`. The PS2 waits 3 seconds for each entry and 15 seconds
for the last one.

If the PS2 never comes home, leave the home address out. Read
[the note about home addresses](#a-home-address-on-someone-elses-network) before
you put it first.

With a fixed address in `udpfs_ip` instead of `dhcp`, also set `udpfs_mask` and
`udpfs_gw` (the router the PS2 is behind), and `udpfs_dns` if you use a name.
All settings are in [CONFIG.md](CONFIG.md#nhddlyaml).

## 5. Check that it works

Start NHDDL from the other network. While it starts, it shows `UDPFS: using`
and the entry that answered, and the server's log shows `new session`.

Some routers don't forward traffic that comes from inside the network. Test the
public name from another connection, for example a phone hotspot.

If it doesn't connect, see [TROUBLESHOOTING.md](TROUBLESHOOTING.md#over-the-internet).

## What keys do and don't protect

Keys keep strangers from connecting, with these limits:
- **Nothing is encrypted.** Someone who can read the traffic between the PS2
  and the server can see the games and saves in it.
- Someone who records a connection can replay it from another address once
  the session has expired.
- **Update both the PS2 and the server.** With keys, the PS2 sends a session
  token with each request packet and acknowledgement. It changes when the
  session resumes. A stranger who can't read the traffic can't fake these
  packets. Someone who can read it can copy the token. Packets from the
  server have no such protection. If either end is running an older version,
  only the connection is signed. Keep backups of your memory cards, for
  example with `-vmc-history`.
- The key is stored as plain text in `nhddl.yaml`. For PS1 games it is also on
  the memory card. Don't lend either out.

For a private connection, put both sides in a VPN such as WireGuard.

### Limiting the damage of a leaked key

- **`-writable`:** PS2s can only create, change or delete files in the folders
  you list. The start script sets it. Use it on any server that is reachable
  from the internet.
- **Failed attempts:** after 10 refused attempts from one IP address within a
  minute, the server ignores that address for 10 minutes. `-auth-fail-limit`
  and `-auth-lockout` change that. A PS2 with the right key still gets in.
- **`-max-devices N -devices-file /path/devices`:** a `*` key then only works for
  the first N consoles that connect with it. The server keeps their MAC
  addresses in the file. It refuses any other console, even with the right key.
  Delete a line to forget a console. Without `-devices-file`, they are forgotten
  when the server restarts.

### A home address on someone else's network

The PS2 can't check that the answer comes from your server, since the server's
reply isn't signed. Many home networks use the same addresses. If you list
`192.168.1.10` first and take the PS2 to another network, a computer there with
that address could answer as your server. If you don't trust the networks you
visit, put the public name first or leave the home address out.

## A PS2 that boots an older ps2sync

ps2sync and NHDDL from before the server list take the whole `udpfs_server`
line as one address, which fails. They then look for a server on the local
network. A PS2 that runs [ps2sync at power-on](PS2SYNC.md) keeps its old copy
until you let NHDDL
[update the boot program](PS2SYNC.md#updating-the-boot-program). Until then, put
the list in `udpfs_servers` and a single entry in `udpfs_server`:

```yaml
udpfs_servers: 192.168.1.10, ps2.example.com
udpfs_server: ps2.example.com
```

New versions use `udpfs_servers` when it is set. Old ones only know
`udpfs_server`.

## Reference

### How a game stays connected

NHDDL passes the server that answered, the key and the PS2's address to
Neutrino. Neutrino looks the name up and connects before the game starts. The
game gets the finished addresses and runs with a smaller network driver without
DHCP and DNS (`ministack_lite.irx`). Neutrino uses the full
`ministack.irx` when that isn't possible, and logs which one it loaded.

When the connection drops, the game waits and goes on once it is back, also if
the PS2's address changed in the meantime. A read gives up after 10 minutes
(`rlim=` in Neutrino's `config/bsd-udpfs.toml`). Saving never gives up.

Neutrino itself uses one server. A list in its `-server=` argument or its config
files only uses the first entry.

### PS2 statistics from a remote console

The PS2 sends statistics to the server it plays from every 5 seconds, on **UDP
18194**. The server can export them as the `ps2.client.*`
[metrics](../udpfsd/README.md#logs-and-metrics), and its log shows the PS2's
connection messages. Forward that port as well if you want them from a console
on another network. Games don't need it.

### Tuning

The defaults suit a home connection. These server options are for difficult
links:

| Option | Default | Meaning |
|---|---|---|
| `-wan-max-payload` | 1280 | Data bytes per packet for a PS2 at a public address (1408 on a local network). 1280 fits a 1420-byte tunnel such as WireGuard's, so packets aren't split. The PS2 tries 1408, 1280 and 1152, so the server refuses values from 1 to 1151 |
| `-max-burst` | 8 | Packets sent back to back. The PS2 adapter's receive buffer holds about 12 |
| `-queued-replies` | 8 | Replies in flight per session |
| `-dead-peer` | 60s | Time without progress before a PS2 counts as gone. Its session is kept, so it can come back |
| `-peer-timeout` | 1h | Idle time before a session and its open files are dropped (at least 10m) |

Each option is also an environment variable, in upper case with `_` for `-`
(`MAX_BURST`, `PEER_TIMEOUT`, ...). `udpfsd -h` lists every option, and the
[server README](../udpfsd/README.md#configuration) has a table.

On the PS2, `udpfs_fhi.irx` asks for more data ahead of time when the round trip
is long. It aims for about 5 MB/s. At 50 ms that is 8 read-ahead blocks of 64 KiB
and 6 direct reads. Up to 13 ms it is 2 and 2, as on a local network. To try
other values, add `rawin=<blocks>` and `ddepth=<reads>` to the
`udpfs_fhi.irx` arguments in `config/bsd-udpfs.toml` (0 picks them from the
round trip). The read-ahead buffer (`ra=`) limits both. The statistics lines
show the values in use, under the same names.
