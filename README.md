# ps2-udpfs-wan

Play PS2 games from a UDPFS server over a WAN link (the internet), not just the local network.

This repo bundles a UDPRDMA **v2** transport and everything that uses it:

- Selective-repeat retransmits with SACK and an adaptive RTO.
- BBR-lite pacing, plus a burst cap sized to the PS2 network adapter's receive FIFO.
- Resumable sessions and exactly-once writes.
- Optional per-device keys, with sign-in lockout.
- DHCP and DNS support on the PS2, so it can reach a server by host name outside its own network.

It is a snapshot of the `wan-v2` branches of three forks, combined into one tree.

| Directory | Based on | What changed |
|---|---|---|
| [`udpfsd/`](udpfsd) | [pcm720/udpfsd](https://github.com/pcm720/udpfsd) | Go server: `udprdma2` transport, `udpfsd -v2`, device keys, `linkemu`/`linkproxy` WAN test tools, a Go v2 client, and a Wireshark dissector |
| [`neutrino/`](neutrino) | [rickgaiser/neutrino](https://github.com/rickgaiser/neutrino) | PS2 IOP `udpfs` v2 client with a read-ahead ring, ministack DHCP/DNS, smap RX fixes, `ps2sync` |
| [`nhddl/`](nhddl) | [pcm720/nhddl](https://github.com/pcm720/nhddl) | Launcher options for v2 UDPFS: `udpfs_server`, `udpfs_key`, `udpfs_ip: dhcp`, `udpfs_gw`, `udpfs_dns` |
| [`scripts/`](scripts) | new | Build, deploy and WAN-emulation helpers |

The protocol specifications are in [`neutrino/iop/udpfs/UDPFS.md`](neutrino/iop/udpfs/UDPFS.md) and [`neutrino/iop/udpfs/UDPRDMA.md`](neutrino/iop/udpfs/UDPRDMA.md).

## Quick start

### 1. Server

You need Go 1.26 or later. CHD support also needs cgo and `libchdr`. See [`udpfsd/README.md`](udpfsd/README.md#building-from-source).

```bash
cd udpfsd
CGO_ENABLED=0 go build -o udpfsd ./cmd/udpfsd   # CSO/ZSO only

./udpfsd -genkey                                 # prints a 32-hex-digit key
echo "* <key>" > keys.txt                        # or "<PS2 MAC> <key>" per console
./udpfsd -v2 -fsroot /path/to/games -keys keys.txt
```

With `-v2`, the server listens for discovery on UDP 62976 and for data on UDP 62977. If you forward these ports to the internet, always use `-keys`. Run `./udpfsd -h` to see every flag, including `-max-devices`, `-auth-fail-limit`, `-max-burst` and `-queued-replies`.

### 2. PS2

Build the IOP modules and the launcher with the [ps2dev](https://github.com/ps2dev/ps2dev) toolchain. The `ps2max/dev` Docker image works. [`scripts/build-ps2.sh`](scripts/build-ps2.sh) builds `ministack.irx` and the three `udpfs_*.irx` variants. Configure nhddl with `-DNEUTRINO_IOP_DIR=$PWD/neutrino/iop` so it builds the v2 smap, ministack and udpfs modules from this tree.

### 3. Configure nhddl

In `nhddl.yaml`:

```yaml
mode: udpfs
udpfs_ip: dhcp
udpfs_server: games.example.net   # host name or IP, optionally :port
udpfs_key: <key>
```

The full option list is in [`nhddl/README.md`](nhddl/README.md#udpfs) and [`nhddl/examples/nhddl.yaml`](nhddl/examples/nhddl.yaml).

## Scripts

| Script | Runs on | What it does |
|---|---|---|
| `sync.sh` | dev machine | Copies the tree with rsync to `$PS2_HOST:~/ps2-netplay` |
| `deploy-server.sh` | dev machine | Runs `sync.sh`, then builds the server image on `$PS2_HOST` |
| `build-server.sh` | build server | Vets, tests and builds `udpfsd` in `golang:1.26` |
| `build-ps2.sh` | build server | Builds the changed IOP modules in `ps2max/dev` |
| `build-ps2sync.sh` | build server | Builds `ps2sync.elf` |
| `mkmanifest.sh <dir>` | build server | Writes the ps2sync manifest |
| `netem.sh` | Linux, as root | Emulates a WAN link per client with `tc` (delay, jitter, loss, rate) |
| `ps2hdd-boot.sh` | Linux, as root | Edits a PS2 HDD's boot config so it launches the v2 nhddl |
| `vmccheck.py <vmc.bin>` | anywhere | Validates a PS2 memory card image |

These scripts set `PS2_HOST=user@host`, `PS2SYNC_SHARE`, `PS2_SRC` and `UDPFSD_SRC` from the environment.

## Testing

- **Server:** `cd udpfsd && go test ./...`. `internal/linkemu` and `cmd/linkproxy` simulate loss, delay and reordering.
- **IOP client against the real server:** `neutrino/iop/udpfs/tests/integration/`.

## Credits and licenses

This work builds on the following projects. Each directory keeps its original license.

- **udpfsd**: Ivan V ([pcm720](https://github.com/pcm720)), 2-clause BSD. See [`udpfsd/LICENSE`](udpfsd/LICENSE).
- **Neutrino** and the original UDPFS/UDPRDMA protocol and Python server: Maximus32 ([rickgaiser](https://github.com/rickgaiser)) and contributors, Academic Free License 3.0. See [`neutrino/LICENSE`](neutrino/LICENSE).
- **NHDDL**: [pcm720](https://github.com/pcm720), Academic Free License 3.0. See [`nhddl/LICENSE`](nhddl/LICENSE).
- **mmceman** (vendored in `nhddl/iop/mmceman`): MMCE Authors, MIT. See [`nhddl/iop/mmceman/LICENSE`](nhddl/iop/mmceman/LICENSE).

The v2 transport, WAN changes and scripts are by [ramseymcgrath](https://github.com/ramseymcgrath). They are released under the license of the directory they are in. Material in `scripts/` is released under the 2-clause BSD license.
