# Building and release contents

This covers what is in the release zips and how to build them from source. To play games, follow the [quick start](QUICKSTART.md) instead.

## What's in a release

Each [release](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases) is built from the tagged commit of this repo and has two kinds of file.

### The server

`udpfsd-<os>-<arch>-<tag>.zip` is the server, one zip per platform:

| OS | Architectures |
|---|---|
| Linux | `x86`, `amd64`, `arm64`, `armv7`, `armv6`, `mipseb`, `mipsel`, `riscv64` |
| macOS | `amd64`, `arm64` |
| Windows | `x86`, `amd64`, `arm64` |

It has `udpfsd` (`udpfsd.exe` on Windows), the start script (`start-server.sh` or `start-server.bat`), the quick start, udpfsd's README and its license.

### Everything else

`ps2-udpfs-wan-<tag>.zip`:

```
ps2/
  neutrino/            copy to the root of the PS2's drive
    neutrino.elf, nhddl-v2.elf, modules/, config/
    ps2sync-boot.elf   the updater again, for NHDDL to install as the boot program
    nhddl.yaml.example rename to nhddl.yaml
  ps2sync.elf          optional: the updater, see PS2SYNC.md
server/
  compose.example.yml  Docker Compose file, builds the server from this repo (with CHD)
  keys.example         format of the keys file
  POPS/                the driver for PS1 games, see PS1.md
scripts/
  mkmanifest.sh        sign the folder ps2sync copies from
  mkcovers.py          pack the covers into one file for ps2sync
  mkcheats.py          make cheat files for a whole library
  ps2hdd-boot.sh       make ps2sync the PS2's boot program (PSBBN Definitive drives)
docs/                  these documents
licenses/              AFL 3.0 (Neutrino, NHDDL), AFL 2.0 (UDPFS Assault), BSD (udpfsd), MIT (mmceman)
README.md
SHA256SUMS
```

In this repo, the example files are in [`examples/`](../examples).

## Building from source

### A whole release

`scripts/release/local.sh [version]` builds everything with Docker the way CI does, into `dist/`. The server part runs outside Docker, so it needs Go 1.26 or later and `make`.

### Server

This needs Go 1.26 or later and makes a server without CHD support, like the ones in a release:

```sh
cd udpfsd
CGO_ENABLED=0 go build -o udpfsd ./cmd/udpfsd
```

For CHD, build with `CGO_ENABLED=1` and libchdr (see [udpfsd's README](../udpfsd/README.md#building-from-source)), or use the `Dockerfile` in `udpfsd/`.

### PS2 programs

- Neutrino and ps2sync build in the `ps2max/dev` Docker image. `scripts/release/build-neutrino.sh` has the steps.
- NHDDL builds in `ghcr.io/ps2homebrew/ps2homebrew`. Configure it with `-DNEUTRINO_IOP_DIR=<repo>/neutrino/iop`, so it uses the v2 smap, ministack and udpfs modules from this repo. `scripts/release/build-nhddl.sh` does this.

## Changes from the upstream projects

The repo combines forks of [udpfsd](https://github.com/pcm720/udpfsd), [Neutrino](https://github.com/rickgaiser/neutrino) and [NHDDL](https://github.com/pcm720/nhddl), and adds ps2sync. These are the main changes to the network part:

- **Transport:** UDPRDMA v2 has selective-repeat retransmits, adaptive timeouts, pacing, and sessions that go on when the PS2's address changes. Writes, such as memory card saves, are applied exactly once.
- **Keys:** with a keys file, the server only answers signed connections from the PS2s in it.
- **Server list:** the PS2 tries up to four addresses or names in order. It looks up names at launch, with the DNS server from its DHCP lease.
- **Less memory in games:** the addresses of the PS2 and the server are worked out before the game starts. The game runs with a network stack without DHCP and DNS (`ministack_lite.irx`), which saves about 9 KiB of IOP RAM.

## Protocol

- [UDPFS.md](../neutrino/iop/udpfs/UDPFS.md) describes the file protocol.
- [UDPRDMA.md](../neutrino/iop/udpfs/UDPRDMA.md) describes the original (v1) transport.
- [wire.go](../udpfsd/udprdma2/wire.go) defines the v2 wire format.
