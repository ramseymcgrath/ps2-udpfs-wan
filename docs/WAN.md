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

## 3. A name (optional, recommended)

Point a DNS name at your public IP (for example an A record or dynamic DNS):
`ps2.example.com -> 203.0.113.7`. The PS2 looks the name up at every launch,
so a changed home IP is picked up at the next boot.

Inside your own network, the name resolves to your public IP. That only
works when the router supports hairpin NAT (most current routers do).
If it doesn't, use the server's LAN address at home, or add a local DNS
override for the name.

## 4. PS2 config

`neutrino/nhddl.yaml`:

```yaml
mode: udpfs
udpfs_ip: dhcp
udpfs_server: ps2.example.com     # or 203.0.113.7, optionally :62977
udpfs_key: 0123456789abcdef0123456789abcdef
```

With a static address, also set `udpfs_mask`, `udpfs_gw` (your router) and,
for a host name, `udpfs_dns`.

## How the in-game connection works

NHDDL passes the server, the key and the PS2's address to Neutrino. Neutrino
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
| `-max-burst` | 8 | DATA packets sent back to back (the PS2 adapter's receive buffer holds about 12) |
| `-queued-replies` | 8 | replies in flight per session |
| `-dead-peer` | 1m | time without progress before a client counts as gone (its session is kept for resume) |
| `-peer-timeout` | 1h | idle time before a session and its open files are dropped (at least 10m with `-v2`) |

Each of these flags also has an environment variable: the name in upper case,
with `_` for `-` (`MAX_BURST`, `PEER_TIMEOUT`, ...). Run `udpfsd -h` for every flag.

## Admin page (Cloudflare Worker)

The admin page runs at `ps2-admin.ramseymcgrath.com`. The Worker reaches
udpfsd through Workers VPC and the home-server tunnel. Keep TCP 8090 private.

1. Run udpfsd with the admin API on the `docker_vlan` address and a token file:

   ```sh
   udpfsd ... -admin-api 192.168.90.88:8090 -admin-token-file /path/to/token
   ```

   The environment variables are `ADMIN_API` and `ADMIN_TOKEN_FILE`.
2. Create an HTTP VPC Service for `192.168.90.88:8090`. The home-server
   `cloudflared` containers can reach it on `docker_vlan` from
   `192.168.90.50` and `192.168.90.53`. Find the tunnel ID with
   `npx wrangler tunnel list` or in the Cloudflare dashboard. Creating
   the service requires the Connectivity Directory Admin role.

   ```sh
   npx wrangler vpc service create udpfsd-admin --type http --http-port 8090 \
     --ipv4 192.168.90.88 --tunnel-id "<home-server tunnel id>"
   ```

   Or send the same request to the API. Set `ACCOUNT_ID` and
   `CLOUDFLARE_API_TOKEN` and replace `<TUNNEL_ID>`.

   ```sh
   curl --fail-with-body -X POST \
     "https://api.cloudflare.com/client/v4/accounts/$ACCOUNT_ID/connectivity/directory/services" \
     -H "Authorization: Bearer $CLOUDFLARE_API_TOKEN" \
     -H "Content-Type: application/json" \
     --data '{"type":"http","name":"udpfsd-admin","http_port":8090,"host":{"ipv4":"192.168.90.88","network":{"tunnel_id":"<TUNNEL_ID>"}}}'
   ```

   Put the returned ID in `service_id` in
   [admin/wrangler.jsonc](../admin/wrangler.jsonc).
3. In Cloudflare Access, create a self-hosted application for
   `ps2-admin.ramseymcgrath.com` with an Allow policy for your email only.
   Copy the Application Audience (AUD) tag into `ACCESS_AUD` and the HTTPS
   team domain into `ACCESS_TEAM_DOMAIN` in `wrangler.jsonc`.
4. From `admin/`, run `npx wrangler secret put ADMIN_TOKEN`. Enter the same
   token as in the server's token file.
5. From `admin/`, run `npm ci && npx wrangler deploy`. The `workers.dev`
   route is off. The Worker checks the Access JWT on every request.
