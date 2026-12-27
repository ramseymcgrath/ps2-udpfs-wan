# Configuration

This covers the settings for the network in `nhddl.yaml` on the PS2, and the options you are most likely to need on the server.

## nhddl.yaml

NHDDL reads `nhddl.yaml` from the folder it starts from, usually `neutrino`. If it isn't there, NHDDL looks for `/nhddl/nhddl.yaml` on the same device. For a home network, this is enough:

```yaml
mode: udpfs
udpfs_ip: dhcp
```

| Key | Value |
|---|---|
| `mode` | Where to look for games: `udpfs` for the server. Repeat the line for more devices (`ata`, `usb`, `mx4sio`, `ilink`, `mmce`, `hdl`). |
| `video` | Video mode of NHDDL's own screens: `ntsc`, `pal` or `480p`. Unset: the PS2's default. |
| `udpfs_ip` | `dhcp`, or a static address for the PS2. Unset: the address in `SYS-CONF/IPCONFIG.DAT` on the memory card, else DHCP. |
| `udpfs_mask`, `udpfs_gw` | With a static address: netmask and router. DHCP provides both. |
| `udpfs_dns` | DNS server for a host name in `udpfs_server`. Unset: the one from DHCP. |
| `udpfs_server` | Up to four IPv4 addresses or host names, separated by commas and tried in order. Each can have a `:port` (default 62977). Leave it out at home, where the PS2 finds the server by broadcast. |
| `udpfs_servers` | The same list, used instead of `udpfs_server` when it is set. Only for a PS2 that boots an [older ps2sync](WAN.md#a-ps2-that-boots-an-older-ps2sync). |
| `udpfs_key` | This PS2's key (32 hex digits), when the server uses `-keys`. |

The list in `udpfs_server` can be up to 159 characters long.

### Games on other devices

NHDDL also lists the games on the drive it starts from. Add a `mode` line for any other device, for example `mode: ata` for the internal hard drive when NHDDL starts from a memory card. Only `.iso` files are listed from a drive.

- With no `nhddl.yaml` at all, NHDDL tries every device except `mx4sio` and `ilink`. This takes longer.
- `ata` and `hdl` are skipped if the PS2 has no hard drive and there is another `mode` line.
- `mx4sio` turns off `mmce`, and memory card slot 2 can't be used with it.
- `hdl` is for hard drives with HD Loader partitions. It doesn't support memory card images.
- If your launcher passes NHDDL any argument that starts with `-`, NHDDL ignores `nhddl.yaml`, with the server and the key in it.

We have only tested `udpfs` and `ata`.

### Static address

If you set a fixed address in `udpfs_ip`, set `udpfs_server` too. Without it (or a `udpfs_key`), only NHDDL uses the fixed address and the game gets one from DHCP.

### Address from DHCP

The PS2 doesn't renew its address during a session, so reserve it on the router if the router gives out addresses for a short time and you play for long.

## The server

### The start script

`start-server.bat` (Windows) and `start-server.sh` (Linux, macOS) are in the server zip. They run this command:

```sh
udpfsd -v2 -fsroot <games folder> -writable "VMC,nhddl,POPS/*/*.VMC"
```

To add options on Windows, open `start-server.bat` in Notepad and put them at the end of the line with `udpfsd.exe`, for example `-vmc-template shared.bin -vmc-history 10`.

On Linux and macOS, you can add them to the last line of `start-server.sh`, or set them as variables in front of the command:

```sh
VMC_TEMPLATE=shared.bin VMC_HISTORY=10 sh start-server.sh /path/to/games
```

Every option has a variable: its name in upper case, with `_` for `-`. The one exception is `PROTO=2` for `-v2`.

### Common options

| Option | Meaning |
|---|---|
| `-v2` | The protocol this project uses. NHDDL and ps2sync need it. |
| `-fsroot <folder>` | Your games folder |
| `-writable <list>` | Folders and files a PS2 can write to. Everything else is read-only. A PS2 only has to write memory cards (`VMC`, `POPS/*/*.VMC`) and NHDDL's own files (`nhddl`). |
| `-vmc-template <card>` | Make [a memory card for each game](MEMORY-CARDS.md) from this card in `VMC` |
| `-vmc-history <number>` | Keep this many versions of each memory card |
| `-preload` | Read a PS2 game's whole file into the PC's memory when it starts, so it doesn't wait for a hard drive |
| `-keys <file>` | Only answer PS2s with a key in this file. [Always use it over the internet](WAN.md#1-keys). |
| `-verbose` | Log more, for finding problems |

[udpfsd's README](../udpfsd/README.md#configuration) and `udpfsd -h` have all options. [WAN.md](WAN.md#tuning) has the ones for slow connections.

### Games folder

The server uses the same folders as Open PS2 Loader (OPL). Only `DVD` or `CD` is needed to start.

```
games/
  DVD/     .iso, .zso or .cso files (.chd with the Docker build)
  CD/      the same, for CD games
  ART/     covers, <game ID>_COV.png
  VMC/     memory card images, see MEMORY-CARDS.md
  CHEATS/  <game ID>.cht files, see CHEATS.md
  POPS/    PS1 games, see PS1.md
  nhddl/   NHDDL's settings and lists
```

The server also makes a `.udpfsd` folder for play times and, with `-vmc-history`, a `.vmc-history` folder.

### Ports

The server uses these UDP ports. Open them in the firewall of the PC it runs on.

| Port | Used for |
|---|---|
| 62976 | A PS2 on the same network finding the server |
| 62977 | Everything else. This is the one to forward for [playing over the internet](WAN.md#2-port-forward). |
| 18194 | Optional: the PS2's log and statistics |

### Docker

The Docker build can also read `.chd` files. It is built from this repo, so you need Docker with Compose and an internet connection the first time.

1. Copy `server/compose.example.yml` from the release to a folder of its own and name it `compose.yml`.
2. Change `/path/to/games` to your games folder. The server runs as user ID 1000, which has to be able to write to that folder, or at least to its `VMC`, `nhddl` and `POPS` folders.
3. For a server that is only used at home, remove the `KEYS` line. Otherwise [make a keys file](WAN.md#1-keys) at `keys/devices` first.
4. A PS2 can't find a server in Docker's own network by broadcast. Either add `network_mode: host` to the service and remove its `ports`, or set `udpfs_server` to the server's address in `nhddl.yaml`.
5. Start it:

   ```sh
   docker compose up -d --build
   ```
