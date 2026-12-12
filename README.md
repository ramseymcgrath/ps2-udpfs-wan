# UDPFS v2 for PS2: play games from a server, at home or over the internet

This lets a PS2 with a network adapter run games stored on a PC or server.
It works on the same LAN, and across the internet. The repo combines forks of
[udpfsd](https://github.com/pcm720/udpfsd) (`udpfsd/`),
[Neutrino](https://github.com/rickgaiser/neutrino) (`neutrino/`) and
[NHDDL](https://github.com/pcm720/nhddl) (`nhddl/`), plus `ps2sync`, which
updates the PS2's own files from the same server.

What is new compared with the stock udpfs:

- **Built for the internet**: the UDPRDMA v2 transport has selective-repeat
  retransmits, adaptive timeouts, pacing and sessions that survive the PS2's
  address changing. Writes (memory card saves) apply exactly once.
- **Signed sessions**: with a key file, the server only answers the PS2s you list.
- **Read-only library**: `-writable VMC,nhddl` lets consoles write memory
  cards and NHDDL's cache, and nothing else.
- **Server by host name**: `udpfs_server: ps2.example.com`. The PS2 looks the
  name up at launch, using the DNS server from its DHCP lease.
- **DHCP**: `udpfs_ip: dhcp`, no static address needed.
- **Smaller in-game footprint**: the PS2's address and the server's address
  are worked out before the game starts and handed in, so the game runs with
  a network stack that has no DHCP or DNS (`ministack_lite.irx`, about 9 KiB
  less IOP RAM).
- **ps2sync**: keeps the PS2's `neutrino/` folder up to date from the server,
  with signed and verified manifests and all-or-nothing updates. It can run
  automatically at every boot, and sets the PS2's clock from the server's.
- **Per-game memory cards with history**: each network game gets its own
  card on the server, made from your shared card, and the server can keep
  the last versions of each card.
- **Cheats**: NHDDL lists a game's codes from `CHEATS/<game ID>.cht` and
  Neutrino applies the ones you pick. Widescreen codes are on by default.

Tested on a fat PS2 with the official network adapter and an internal HDD
(PSBBN Definitive / OSDMenu layout). It was tested both on the LAN and through
a public address, with a port-forwarding router and Docker.
It is still experimental: keep backups of your memory cards.

## What's in a release

Each [release](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases) is
built from the tagged commit of this repo and has two kinds of file.

`udpfsd-<os>-<arch>-<tag>.zip` is the standalone server, one zip per platform,
with `udpfsd` (`udpfsd.exe` on Windows) and the udpfsd README:

| OS | Architectures |
|---|---|
| Linux | `x86`, `amd64`, `arm64`, `armv7`, `armv6`, `mipseb`, `mipsel`, `riscv64` |
| macOS | `amd64`, `arm64` |
| Windows | `x86`, `amd64`, `arm64` |

`ps2-udpfs-wan-<tag>.zip` is everything else:

```
ps2/
  neutrino/          copy to the root of the PS2's exFAT drive as neutrino/
    neutrino.elf, nhddl-v2.elf, modules/, config/
    nhddl.yaml.example  -> rename to nhddl.yaml and edit
  ps2sync.elf        optional: the updater (see "Keeping the PS2 up to date")
server/
  compose.example.yml  Docker Compose service, built from this repo (CHD supported)
  keys.example         key file format
scripts/
  mkmanifest.sh      sign the folder ps2sync copies from (run on the server)
  ps2hdd-boot.sh     make ps2sync the PS2's boot program (PSBBN Definitive drives)
docs/
  WAN.md             playing over the internet: port forward, DNS, keys
  PS2SYNC.md         ps2sync and automatic updates
  TROUBLESHOOTING.md logs, common errors
licenses/            AFL 3.0 (Neutrino, NHDDL), BSD (udpfsd), MIT (mmceman)
README.md
SHA256SUMS
```

In this repo, the server and PS2 examples are in [`examples/`](examples).

## Quick start (same LAN)

### 1. Server

Your game folder uses the usual OPL layout:

```
games/
  DVD/  *.iso, *.zso, *.cso (*.chd with the Docker build)
  CD/
  VMC/  memory card images (one per game, see "Memory cards")
  CHEATS/  <game ID>.cht cheat files (optional, see "Cheats")
  ART/  CFG/  (optional)
```

Run the server with the standalone binary:

```sh
./udpfsd -v2 -fsroot /path/to/games -writable VMC,nhddl
```

On Windows: `udpfsd.exe -v2 -fsroot C:\path\to\games -writable VMC,nhddl`.

`-writable` makes everything outside those folders read-only. Consoles only
need to write memory cards (`VMC/`) and NHDDL's cache (`nhddl/`).

Or with Docker (see `server/compose.example.yml`):

```sh
docker compose up -d --build ps2-udpfs
```

The server listens on UDP **62976** (discovery) and **62977** (data). On the
same LAN, the PS2 finds it by broadcast.

### 2. PS2

1. Copy `ps2/neutrino/` to the root of the PS2's exFAT drive (internal HDD
   or USB) as `neutrino/`.
2. Rename `nhddl.yaml.example` to `nhddl.yaml`. For the LAN, this is enough:
   ```yaml
   mode: udpfs
   udpfs_ip: dhcp
   ```
   Add `mode: ata` (or `usb`) as a second line to also list games from the
   PS2's own drive.
3. Start `neutrino/nhddl-v2.elf` from your launcher (OSDMenu, wLaunchELF, ...).
   Your server's games appear in the list.

Over the internet: see [docs/WAN.md](docs/WAN.md). In short, run the server
with `-keys`, forward UDP 62977, and set `udpfs_server` and `udpfs_key` in
`nhddl.yaml`.

## Admin web UI

udpfsd can serve a small web page for watching and managing a v2 server: who
is connected and what they are playing, the game library, free disk space,
the device list and recent log lines. It is off unless you set `-http` (or
`HTTP_ADDR`), and it listens on TCP, separate from the UDP ports the PS2 uses.

On the machine running udpfsd:

```sh
./udpfsd -v2 -fsroot /path/to/games -writable VMC,nhddl -http 127.0.0.1:8080
```

Then open http://127.0.0.1:8080. On a loopback address no token is needed.

To reach it from another machine (or from outside a Docker container), give it
a token and listen on all interfaces:

```sh
HTTP_TOKEN=$(./udpfsd -genkey) ./udpfsd -v2 -fsroot /path/to/games -http 0.0.0.0:8080
```

The page asks for the token once and keeps it in that browser. udpfsd refuses
to start with `-http` on a non-loopback address and no token. The UI is plain
HTTP, so keep it on your LAN or behind a VPN or a TLS reverse proxy. Do not
forward its port to the internet.

From the UI you can disconnect a session (the console can connect again) and
forget a console that took a shared-key slot under `-max-devices`. Everything
else is read-only: it does not change files, keys or settings.

## nhddl.yaml reference (udpfs keys)

| Key | Value |
|---|---|
| `mode` | `udpfs`. Repeat the line for more devices (`ata`, `usb`, `mx4sio`, `ilink`, `mmce`, `hdl`) |
| `udpfs_ip` | `dhcp`, or the PS2's static address. Unset: `SYS-CONF/IPCONFIG.DAT` from the memory card, else DHCP |
| `udpfs_mask`, `udpfs_gw` | with a static address: netmask and router (DHCP provides both) |
| `udpfs_dns` | DNS server for a host name in `udpfs_server` (default: from the DHCP lease) |
| `udpfs_server` | server `address` or `host.name`, optional `:port` (default 62977). Omit on a LAN to use broadcast |
| `udpfs_key` | this PS2's 32-hex-digit key, when the server uses `-keys` |

The DHCP lease is not renewed during a session. For long sessions on a
network with short leases, reserve the PS2's address on your router.

## Memory cards

Network games save to memory card images in the share's `VMC/` folder.

- **Shared card:** set it in `nhddl/global.yaml`, for example `mc0: /VMC/shared.bin`.
- **Per-game cards:** with a shared card set, each game uses its own card,
  `VMC/<game ID>_0.bin`, for example `VMC/SLUS_212.69_0.bin`.
  - Run the server with `-vmc-template shared.bin` (`VMC_TEMPLATE`) and it
    makes a game's card the first time the game is launched, as a copy of
    the shared card, so existing saves carry over.
  - To set up a whole library at once, copy the shared card to
    `VMC/<game ID>_0.bin` for each game while the PS2 is off. The game IDs
    are the ones on NHDDL's title screen.
  - When a game's card can't be opened, the game uses the shared card.
    `nhddl/launch-args.txt` says which card a launch used, and why.
  - Pick "Memory card" in a game's options to use the shared card instead,
    or to turn memory card emulation off for that game.
- **Undoing a bad session:** run the server with `-vmc-history N` (`VMC_HISTORY`). It keeps the last N versions of each card in `.vmc-history/<card>/`, saved each time a game opens the card. To go back, copy a version over the card while the PS2 is off.

## Cheats

Put cheat files in the share's `CHEATS/` folder, one per game, named
`<game ID>.cht` (OPL's `.cht` format). NHDDL also looks in `CHEATS/` on the
PS2's own drive first.

- **Choosing:** open a game's options and pick "Cheats". The list shows
  each code and how many of Neutrino's 250 code lines and 5 hooks the
  selection uses. Your choice is saved in the game's options.
- **Defaults:** codes with "widescreen" in their name are on until you
  change the selection.
- **Game versions:** some releases share a game ID, such as GTA San Andreas
  v1.03 and v3.00, but codes only work on the release they were made for.
  When the cheat file's title names a version, like `(v1.03)`, and the ISO
  name names a different one, NHDDL doesn't list or apply the cheats.
## Keeping the PS2 up to date

`ps2sync.elf` copies a `NEUTRINO-V2/` folder from the server onto the PS2's
internal HDD (`mass0:/neutrino`). Every file is checked against a signed
manifest, and either the whole set is updated or nothing is. The old files
are kept in `neutrino-bak/`. It can run at every power-on and then start
NHDDL, so a console updates itself. See [docs/PS2SYNC.md](docs/PS2SYNC.md).

## Known limits

- The standalone binaries are built without cgo, so they cannot read CHD.
  Use the Docker build, or build with cgo and libchdr.
- Wi-Fi bridges (e.g. USB-powered Vonets) work in bridge mode. They can take
  20 to 40 s to join after power-on, longer than ps2sync waits for DHCP (15 s), so
  the first boot may skip the sync. 2.4 GHz may stutter in video-heavy games.
- Some SSDs do not work behind the PS2 network adapter's IDE interface (the
  PS2 hangs at boot, then shows the browser). That is a drive compatibility
  issue, not this build.
- ps2sync falls back to the address 192.168.3.5 when DHCP fails. Pass
  `ip=a.b.c.d` to pick another.
- The PS2 kernel passes at most 256 bytes of arguments to a program. NHDDL
  passes the game and memory card paths in a config file (`nhddl-launch.toml`,
  next to `neutrino.elf`) to stay under it, but long extra arguments in a
  game's options can still go over. The launch then stops on a black screen.
  `nhddl/launch-args.txt` shows how many bytes the last launch used.

## Building from source

- **Server**: Go 1.25 or later. `cd udpfsd && CGO_ENABLED=0 go build -o udpfsd ./cmd/udpfsd`
  builds a server without CHD. For CHD, build with `CGO_ENABLED=1` and libchdr
  (see [udpfsd/README.md](udpfsd/README.md#building-from-source)), or use the
  `Dockerfile` in `udpfsd/`.
- **PS2**: Neutrino and ps2sync build in the `ps2max/dev` Docker image, NHDDL
  in `ghcr.io/ps2homebrew/ps2homebrew`. Configure NHDDL with
  `-DNEUTRINO_IOP_DIR=<repo>/neutrino/iop` so it uses the v2 smap, ministack
  and udpfs modules from this tree.
- `scripts/release/local.sh [version]` builds a whole release with Docker the
  way CI does, into `dist/`.

The file protocol is described in
[`neutrino/iop/udpfs/UDPFS.md`](neutrino/iop/udpfs/UDPFS.md), and the original
(v1) transport in [`neutrino/iop/udpfs/UDPRDMA.md`](neutrino/iop/udpfs/UDPRDMA.md).
The v2 wire format is defined in [`udpfsd/udprdma2/wire.go`](udpfsd/udprdma2/wire.go).

## Credits and licenses

This work builds on the following projects. Each directory keeps its original license.

- **udpfsd**: Ivan V ([pcm720](https://github.com/pcm720)), 2-clause BSD. See [`udpfsd/LICENSE`](udpfsd/LICENSE).
- **Neutrino** and the original UDPFS/UDPRDMA protocol and Python server: Maximus32 ([rickgaiser](https://github.com/rickgaiser)) and contributors, Academic Free License 3.0. See [`neutrino/LICENSE`](neutrino/LICENSE).
- **NHDDL**: [pcm720](https://github.com/pcm720), Academic Free License 3.0. See [`nhddl/LICENSE`](nhddl/LICENSE).
- **mmceman** (vendored in `nhddl/iop/mmceman`): MMCE Authors, MIT. See [`nhddl/iop/mmceman/LICENSE`](nhddl/iop/mmceman/LICENSE).
- [PSBBN Definitive Project](https://github.com/CosmicScale/PSBBN-Definitive-Project) and OSDMenu by their authors: the drive layout and boot menu ps2sync and `ps2hdd-boot.sh` are built around.

The v2 transport, WAN changes, ps2sync and scripts are by [ramseymcgrath](https://github.com/ramseymcgrath). They are released under the license of the directory they are in. Material in `scripts/` is released under the 2-clause BSD license.
