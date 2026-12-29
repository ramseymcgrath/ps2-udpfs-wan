# udpfsd: UDPFS server

A Go implementation of the UDPFS/UDPRDMA server used for serving filesystems and block devices to a PlayStation 2 over the network.

This is a fork of [pcm720's udpfsd](https://github.com/pcm720/udpfsd) and part of [ps2-udpfs-wan](../README.md). To set up a server and a PS2 with it, follow the [quick start](../docs/QUICKSTART.md). This page is the reference for the server.

**Always start it with `-v2`** for the NHDDL, Neutrino and ps2sync from this repo. The default is the original v1 protocol, for upstream's PS2 programs.

## Overview

### Server Features

- UDPFS and UDPBD (as UDPFS subset) protocols
- Serve a filesystem directory, a block device image, or both at once
- On-the-fly decompression of CSO, ZSO, and CHD disc images
- Multiple concurrent clients
- Read-only mode, or writes limited to some folders or files (`-writable`)
- Per-game memory cards made from a template card on first open (`-vmc-template`), and a history of each card's last versions (`-vmc-history`)
- The server's time, for clients that set their clock: a stat of `/.udpfs-now` returns the current UTC time as its modification time (ps2sync uses it)
- A file's SHA-256 for clients that check a copy: `/.udpfs-sha256/<path>` reads as the hex SHA-256 of `<path>` (the decompressed ISO for a compressed image). The first open starts hashing and fails with EAGAIN until the sum is ready (NHDDL uses it for games copied to the PS2)
- Memory cards in sync with a PS2's drive: `/.udpfs-cards/list.txt` lists the SHA-256, time and path of each game's card with saves on it (`VMC/<title ID>_<slot>.bin`), after a line with the template's. `/.udpfs-cards/<SHA-256>/<path>` reads that version of a card, and writing a whole card there replaces it once the file is closed and the hash matches. The version it replaces goes to the history. A card that more than four games have in common counts as an earlier template and isn't listed. Neither is a formatted card with nothing on it. The server hashes all cards when it starts, and the list fails with EAGAIN until that is done (NHDDL uses this to sync saves)

This server is based on the original [UDPFS server from Neutrino](https://github.com/rickgaiser/neutrino/blob/master/pc/udpfs_server.py), written in Python.  
The Go port keeps the same protocol (v1) and feature set. Compared to the original, it adds:

- Isolated session and handle state per client, so several PS2s can use the same server at once.
- Discovery and data handling run in separate goroutines, so one client’s traffic or decompression does not block others.
- More handles (256 vs 32) and automatic cleanup of idle peers and opened files.
- Single binary and environment-variable configuration for containers and embedded devices.

This fork adds the v2 protocol (`-v2`), with keys, sessions that survive address changes, and retransmits made for internet connections. See [Playing over the internet](../docs/WAN.md).

### Recently played and play time

When serving a folder over v2, the server starts a play when the in-game
module reads sectors from an ISO image. Loader reads do not count. The
server identifies a console by the MAC address in its signed HELLO, or by
its IP address for an unsigned HELLO. A play ends when the console starts
another game, goes more than 15 minutes without an in-game image read, or
the server shuts down. Play time runs from the first read to the last read,
rounded down to whole seconds. A single read still counts as a play.

The server appends completed plays to `.udpfsd/plays.jsonl` under the share
root. Each line contains `console`, `path` relative to the share root,
`start` in Unix seconds, and `seconds` played. It also contains `game_id`
when the image file name contains a game ID. The server reads the log and
computes totals at startup. The `.udpfsd` directory is hidden from v2 clients.

A console can open the read-only file `nhddl/plays.txt` to get a snapshot of
its own totals, including its current play through the latest read. The
file has one line per game, most recently played first. Each line is
`<game ID or -> <last played Unix seconds> <total seconds> <path>`, with
ties sorted by path. The path is relative to the share root and may
contain spaces.

Use `-plays=false` or `PLAYS=false` to turn off recording and the summary file.

## Usage

### Prerequisites

- A directory containing files to serve (for filesystem mode)
- Optionally, a block device image for UDPBD over UDPRDMA
- `udpfsd` binary (or `udpfsd.exe` on Windows)

Pre-built archives are available in [Releases](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases).  
Each archive contains `udpfsd` (or `udpfsd.exe` on Windows), a start script (`start-server.sh` or `start-server.bat`), the quick start, this README and the license.  
Download the archive for your platform and extract it.

*`<version>` is the release tag.*

| Platform | Architecture               | Release archive                      |
|----------|----------------------------|--------------------------------------|
| Linux    | IA-32 (x86)                | `udpfsd-linux-x86-<version>.zip`     |
| Linux    | AMD64 (x86-64)             | `udpfsd-linux-amd64-<version>.zip`   |
| Linux    | ARM 64-bit                 | `udpfsd-linux-arm64-<version>.zip`   |
| Linux    | ARM v7 (32-bit)            | `udpfsd-linux-armv7-<version>.zip`   |
| Linux    | ARM v6 (32-bit)            | `udpfsd-linux-armv6-<version>.zip`   |
| Linux    | MIPS32 BE (softfloat)      | `udpfsd-linux-mipseb-<version>.zip`  |
| Linux    | MIPS32 LE (softfloat)      | `udpfsd-linux-mipsel-<version>.zip`  |
| Linux    | RISC-V (64-bit)            | `udpfsd-linux-riscv64-<version>.zip` |
| macOS    | AMD64                      | `udpfsd-macos-amd64-<version>.zip`   |
| macOS    | ARM 64-bit (Apple Silicon) | `udpfsd-macos-arm64-<version>.zip`   |
| Windows  | IA-32 (x86)                | `udpfsd-windows-x86-<version>.zip`   |
| Windows  | AMD64 (x86-64)             | `udpfsd-windows-amd64-<version>.zip` |
| Windows  | ARM 64-bit                 | `udpfsd-windows-arm64-<version>.zip` |

> **Note:** Pre-built binaries support only CSO and ZSO.  
For CHD, use [Docker](../docs/CONFIG.md#docker) or build from source with CGO (see [building from source](#building-from-source)).

### Quick start

The start script makes a games folder and starts the server with the options most people need. To start it yourself, serve a directory (Linux/macOS):
```bash
$ ./udpfsd -v2 -fsroot /path/to/files -writable 'VMC,nhddl,POPS/*/*.VMC'
```

Windows (PowerShell or cmd):
```powershell
> .\udpfsd.exe -v2 -fsroot C:\path\to\files -writable "VMC,nhddl,POPS/*/*.VMC"
```

Or serve a block device image:
```bash
$ ./udpfsd -v2 -bdpath /path/to/image.iso
```

Both options can be used at the same time.

At least one of `-fsroot` or `-bdpath` is required. If you omit both, the server uses the `fsroot` directory in its current working directory as the filesystem root.  
If this directory does not exist, the server prints an error and exits.

### Configuration

udpfsd supports both command-line options and environment variables.  
Environment variable names are the uppercase form of the flag name with hyphens replaced by underscores (`-v2` is `PROTO=2`). When both are set, the environment variable wins. The server doesn't start with a value it can't read, such as `RO=yes`. `udpfsd -h` lists everything:

| Environment Variable | Flag | Description |
|---------------------|--------------------|-------------|
| `FSROOT` | `-fsroot` | Root directory to serve files from (default: `./fsroot`) |
| `BDPATH` | `-bdpath` | Path to block device/image to serve |
| `PROTO=2` | `-v2` | Serve the v2 protocol. The PS2 programs from this repo need it |
| `PORT` | `-port` | UDP port for discovery (default: 62976 with `-v2`, else 62966) |
| `BIND` | `-bind` | Address and port for data connection, e.g. `0.0.0.0:62977` or `192.168.1.1:62977` (default: `:62977` with `-v2`, else `:0` = any port). With `-v2`, it needs the port |
| `KEYS` | `-keys` | v2: file with the keys of the PS2s that may connect, one `<MAC> <key>` per line. A `*` for the MAC is a key any PS2 can use. Everyone else is ignored. Use it on any server that is reachable from the internet (see [WAN.md](../docs/WAN.md#1-keys)) |
|  | `-genkey` | Print a new random key for the keys file and exit |
| `SECTOR_SIZE` | `-sector-size` | Sector size for block device in bytes (default: 512) |
| `RO` | `-ro` | Serve in read-only mode |
| `FOLLOW_SYMLINKS` | `-follow-symlinks` | Let symlinks under `-fsroot` point anywhere on the host. By default a path that leaves `-fsroot` through a symlink is refused (links that stay inside still work) |
| `V1_ALLOW_PUBLIC` | `-v1-allow-public` | v1 only: also answer public ip addresses. By default v1 answers private, loopback, link-local and `100.64.0.0/10` addresses only, since it has no handshake and a spoofed request can make it send data to someone else. Use `-v2` for internet access |
| `V2_ALLOW_PUBLIC` | `-v2-allow-public` | v2 without `-keys`: also answer public ip addresses. By default a server without keys answers private, loopback, link-local and `100.64.0.0/10` addresses only. Use `-keys` for internet access |
| `WRITABLE` | `-writable` | Folders (comma-separated, relative to `-fsroot`) that clients may write to, e.g. `VMC,nhddl`. An entry with a `*` is a pattern for single files: `POPS/*/*.VMC` lets consoles create and write the memory cards of PS1 games, and make the games' folders for them, but not remove them or change other files. An entry with an extension that isn't an existing folder is a single file, e.g. `nhddl/recent.txt`. Everything else is then read-only. Unset: the whole root is writable |
| `VMC_HISTORY` | `-vmc-history` | Versions of each memory card in `VMC/` to keep in `.vmc-history/<card>/` under the FS root. The server copies a card there before a client opens it for writing, unless it hasn't changed since the last copy. To undo a bad session, copy a version back over the card. 0 (default) turns it off |
| `VMC_TEMPLATE` | `-vmc-template` | Card in `VMC/` to copy when a client opens a missing per-game card (`VMC/<title ID>_<slot>.bin`), e.g. `shared.bin`. NHDDL gives each network game its own card this way. Empty (default) turns it off |
| `PRELOAD` | `-preload` | v2: when a PS2 game starts, read its whole file in the background, and again every 2 minutes until it has read nothing for 30 minutes, so the OS keeps it in memory and the game doesn't wait for a hard drive. Reads at the start can be slower while this runs. PS1 games and files open for writing (memory cards) are left out, and on Linux also a file larger than half of the available memory. Default false |
| `PLAYS` | `-plays` | Record recent games and play time per console when serving a folder over v2. Default true |
| `MAX_DEVICES` | `-max-devices` | v2 with a shared (`*`) key: the key works for the first N consoles that connect with it, and is refused from any other afterwards (default: 0 = no limit) |
| `DEVICES_FILE` | `-devices-file` | v2 with `-max-devices`: file the server keeps those consoles in, one MAC per line. Delete a line to forget one |
| `AUTH_FAIL_LIMIT` | `-auth-fail-limit` | v2 with `-keys`: refused connection attempts from one IP address within a minute before it is ignored (default: 10, negative = never). A PS2 with the right key is never ignored |
| `AUTH_LOCKOUT` | `-auth-lockout` | v2 with `-keys`: how long such an address is ignored (default: 10m) |
| `VERBOSE` | `-verbose` | Enable verbose output. With `LOG_LEVEL` unset, also logs at debug level |
| `LOG_FORMAT` | `-log-format` | `text` (default: `key=value` fields) or `json` (one JSON object per line, for log collectors) |
| `LOG_LEVEL` | `-log-level` | Lowest level logged: `debug`, `info` (default), `warn` or `error` |
| `METRICS` | `-metrics` | v1 only: enable server statistics logging. For v2, see [Logs and metrics](#logs-and-metrics) |
| `METRICS_PERIOD` | `-metrics-period` | v1 only: metric logging period in Go time.Duration format (default: 1m) |
| `NSTAT_PORT` | `-nstat-port` | v2: UDP port for the statistics and log lines the PS2s send (default: 18194, 0 = off) |
| `NO_COMPRESSION` | `-no-compression` | Disable transparent decompression for CHD/CSO/ZSO (enabled by default) |
| `COMPRESSION_CACHE_SIZE` | `-compression-cache-size` | Number of cached blocks per file (default: 32) |
| `PEER_TIMEOUT` | `-peer-timeout` | Time before inactive peer gets removed in Go time.Duration format (default: 1h, at least 10m with `-v2`) |
| `DEAD_PEER` | `-dead-peer` | v2: time without progress before a PS2 counts as unreachable (default: 60s). Its session is kept |
| `MAX_BURST` | `-max-burst` | v2: packets sent back to back to one PS2 (default: 8, negative = no limit) |
| `MAX_RATE` | `-max-rate` | v2: most data bytes per second sent to one PS2 (default: 0 = no limit). Try it if a PS2 on a fast local network loses many packets |
| `QUEUED_REPLIES` | `-queued-replies` | v2: replies in flight per session (default: 8) |
| `WAN_MAX_PAYLOAD` | `-wan-max-payload` | v2: largest payload per packet for a PS2 at a public address (default: 1280, negative = 1408 as on a LAN) |

### Logs and metrics

Logs are structured (Go's `log/slog`): every line has a time, a level, a
message and fields such as `component` (`fs`, `udpfsd2`, ...), `session`,
`device`, `path` and `err`. Set `LOG_FORMAT=json` to get one JSON object
per line for Vector, Datadog, Loki and similar collectors.

With `-v2`, the server logs its session counters when it stops, and when it
gets SIGUSR1 (`kill -USR1 <pid>`, not on Windows). `ps2: <ip> ...` lines come
from the PS2s that are connected.

The server exports metrics with OpenTelemetry over OTLP/HTTP when an OTLP
endpoint is set, using the standard OpenTelemetry environment variables:

| Variable | Meaning |
|---|---|
| `OTEL_EXPORTER_OTLP_ENDPOINT` | Collector base URL, e.g. `http://otel-collector:4318`. Metrics go to `/v1/metrics`. Unset: no export |
| `OTEL_EXPORTER_OTLP_METRICS_ENDPOINT` | Full metrics URL, instead of the base URL |
| `OTEL_EXPORTER_OTLP_HEADERS` | Headers for the collector, e.g. an API key |
| `OTEL_METRIC_EXPORT_INTERVAL` | Milliseconds between exports (default 60000) |
| `OTEL_SERVICE_NAME`, `OTEL_RESOURCE_ATTRIBUTES` | Resource attributes. The service name defaults to `udpfsd` |
| `OTEL_SDK_DISABLED=true`, `OTEL_METRICS_EXPORTER=none` | Turn the export off |

Exported metrics:

- **Server counters:** `udpfsd.sessions` (live sessions), `udpfsd.session.resets`, `.rebinds`, `.resumes`, `.dead_peers` and `.evicted`, `udpfsd.writes.applied` and `.duplicates`, and `udpfsd.auth.rejected` and `.lockouts`.
- **Files:** `udpfsd.vmc.cards_created`, `udpfsd.vmc.history_saved`, `udpfsd.fs.open_refused` and `udpfsd.fs.hashes_done`.
- **Per console:** the transport metrics that `DOGSTATSD_ADDR` also sends, with a `peer` attribute (the client IP): `udpfsd.srtt_ms`, `udpfsd.cwnd`, `udpfsd.loss_ratio`, `udpfsd.queue_depth`, `udpfsd.request_ms`, `udpfsd.retransmits`, `udpfsd.tx_bytes`, `udpfsd.stall` and `udpfsd.rebinds`, and the PS2's own counters as `ps2.client.*`. Sessions from one IP add up: `srtt_ms` is the highest, the other gauges and the counters are sums. A console stops being reported when its session ends or it has sent nothing for the dead-peer time.
- **Temporality:** gauges, counters and histograms are exported as delta, so a series stops when nothing records it. `OTEL_EXPORTER_OTLP_METRICS_TEMPORALITY_PREFERENCE=cumulative` makes counters and histograms cumulative again. Gauges stay delta.

`DOGSTATSD_ADDR` (a DogStatsD `host:port`) still works, alone or together
with OTLP.

### Limitations

- Only one client may have a given file open for writing at a time.  
  While a file is open for writing, other clients cannot open that file for reading or writing.
- At most 32 sessions with `-v2`. When another PS2 connects, the server drops an idle session.

### Examples

```bash
# Serve files from a specific directory in read-only mode
$ PROTO=2 FSROOT=/mnt/files RO=1 udpfsd
$ udpfsd -v2 -fsroot /mnt/files -ro

# Verbose logging
$ PROTO=2 FSROOT=/path/to/files VERBOSE=1 udpfsd
$ udpfsd -v2 -fsroot /path/to/files -verbose

# Turn decompression off (it is on by default)
$ PROTO=2 FSROOT=/path/to/files NO_COMPRESSION=1 udpfsd
$ udpfsd -v2 -fsroot /path/to/files -no-compression

# Bind to specific interface with read-only mode, serving both directory and block device
$ PROTO=2 BDPATH=/mnt/exfat.img FSROOT=/shared BIND=192.168.1.100:62977 RO=1 udpfsd
$ udpfsd -v2 -bdpath /mnt/exfat.img -fsroot /shared -bind 192.168.1.100:62977 -ro

# Use environment variables instead of command-line arguments
export PROTO=2
export FSROOT=/mnt/files
export BDPATH=/images/exfat.img
export COMPRESSION_CACHE_SIZE=64
$ udpfsd
```

## Compression Support

By default, the server enables transparent decompression for **CHD**, **CSO**, and **ZSO** images, serving them as if they were raw disc images.  
On-the-fly decompression is used **only** when the client opens the virtual name produced by directory listings (the real filename with `.iso` appended, see [Opening a file](#opening-a-file)).  
If the client opens the file by its actual name on disk (e.g. `game.cso`), the server returns the compressed file bytes unchanged.

To disable compression support, use the `-no-compression` flag or set `NO_COMPRESSION=1`.

The decompression cache stores recently accessed blocks per file using an LRU strategy.  
The default cache size is 32 blocks, configurable via `COMPRESSION_CACHE_SIZE`.

### Directory listings

When compression support is enabled, if a file is stored as a compressed image (for example `game.cso` or `disc.zso`), the name returned to the client has `.iso` appended (e.g. `game.cso.iso`).  
The reported size is the uncompressed disc size, not the compressed file size on disk.

### Opening a file

When compression support is enabled: when the client opens a path that ends in `.iso` and no file exists at that exact name, the server drops the trailing `.iso` and, if that path names a supported compressed image on disk, serves it **decompressed** (e.g. `game.cso.iso` → underlying `game.cso`).

If the client opens the compressed file by its **real** extension and the file exists at that path, the server opens it as a normal file: reads see the **compressed** contents on disk, not a decompressed ISO.

When compression support is disabled, all files (including compressed images) are served as-is without any decompression behavior.

Plain `.iso` files and other non-compressed files are listed and opened unchanged in both modes.

## Protocol Details

For complete protocol specifications, see:

- [UDPFS protocol](../neutrino/iop/udpfs/UDPFS.md), with the differences in v2
- [UDPRDMA v2](udprdma2/wire.go), the packet format in the code
- [UDPRDMA protocol (v1)](../neutrino/iop/udpfs/UDPRDMA.md)
- [Wireshark dissector (v1)](docs/wireshark/README.md)

## Building from source

### Prerequisites

- Go 1.26 or later
- libchdr for CHD support (optional, requires CGO)

### Building with CGO (Required for CHD support)

To build the server **with full CHD support**, you must:

1. Install `libchdr` on your system:
   - **Debian/Ubuntu**: `sudo apt install libchdr0 libchdr-dev`
   - **Arch Linux**: `libchdr-git` from AUR
   - Build from [source](https://github.com/rtissera/libchdr)

2. Enable CGO and build manually:
   ```bash
   export CGO_ENABLED=1
   go build -o bin/udpfsd ./cmd/udpfsd
   ```

### Building without CGO (CSO/ZSO only)

If you don't need CHD support:
```bash
CGO_ENABLED=0 go build -o bin/udpfsd ./cmd/udpfsd
```

To build all release targets (Linux, macOS and Windows, multiple architectures), run `make` in this folder. Binaries are written to `build/`.

## Troubleshooting

Common issues with the server itself. For a PS2 that can't connect, keys, games and saves, see [Troubleshooting](../docs/TROUBLESHOOTING.md). Run the server with `-verbose` to see more detail about discovery and errors in the server logs.

- **"failed to initialize filesystem"**: the server exits with this when `-fsroot` is not a directory or `-bdpath` cannot be opened. Check that paths exist, that the user has read access (and write access if not using `-ro`), and that the block device or image file is not in use elsewhere.

- **CHD not working**: pre-built binaries do not include CHD support. Use [Docker](../docs/CONFIG.md#docker), or build from source with CGO and libchdr (see [Building from source](#building-from-source)).

- **Client can't connect**: check that the server runs with `-v2`, that UDP 62976 (discovery) and 62977 (data) are open in your firewall, and that `-bind` matches an interface the client can reach. [Troubleshooting](../docs/TROUBLESHOOTING.md#the-ps2-cant-find-or-reach-the-server) has the messages of the PS2 and the server.

- **"Wrong packet type 2 (expected 0/DISCOVERY)"** (in server logs, v1 only): the client is probably on an older Neutrino (before v1.8.0-13) with an incompatible UDPFS protocol. Upgrade to the latest Neutrino. This also happens when the client sends data to the discovery port by mistake, so check that the client is not configured to use the discovery port for data.

- **Client timeouts / "got unexpected sequence number"** (in server logs, v1 only): if the server has multiple interfaces on the same network (e.g., wired and Wi-Fi), the client can receive duplicate packets or bind to the wrong interface. Bind the data connection to a single interface with `-bind` and that interface’s IP (e.g. `-bind 192.168.1.100` or `BIND=192.168.1.100`). Run the server with `-verbose` to see these messages when the client times out.

## License

See [LICENSE](LICENSE).

## Credits

- Rick Gaiser for [Neutrino](https://github.com/rickgaiser/neutrino) and UDPFS
