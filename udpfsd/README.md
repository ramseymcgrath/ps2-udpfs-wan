# udpfsd: UDPFS server

A Go implementation of the UDPFS/UDPRDMA server used for serving filesystems and block devices to a PlayStation 2 over the network.

## Overview

### Server Features

- UDPFS and UDPBD (as UDPFS subset) protocols
- Serve a filesystem directory, a block device image, or both at once
- On-the-fly decompression of CSO, ZSO, and CHD disc images
- Multiple concurrent clients
- Read-only mode, or writes limited to some folders (`-writable`)
- Optional JSON admin API for connected consoles, memory cards and card restores (`-admin-api`)
- Per-game memory cards made from a template card on first open (`-vmc-template`), and a history of each card's last versions (`-vmc-history`)
- The server's time, for clients that set their clock: a stat of `/.udpfs-now` returns the current UTC time as its modification time (ps2sync uses it)

This server is based on the original [UDPFS server from Neutrino](https://github.com/rickgaiser/neutrino/blob/master/pc/udpfs_server.py), written in Python.  
The Go port keeps the same protocol and feature set. Compared to the original, it adds:

- Isolated session and handle state per client, so several PS2s can use the same server at once.
- Discovery and data handling run in separate goroutines, so one client’s traffic or decompression does not block others.
- More handles (64 vs 32) and automatic cleanup of idle peers and opened files.
- Single binary and environment-variable configuration for containers and embedded devices.

## Usage

### Prerequisites

- A directory containing files to serve (for filesystem mode)
- Optionally, a block device image for UDPBD over UDPRDMA
- `udpfsd` binary (or `udpfsd.exe` on Windows)

Pre-built archives are available in [Releases](https://github.com/pcm720/udpfsd/releases).  
Each archive contains a single binary named `udpfsd` (or `udpfsd.exe` on Windows) plus this README.  
Download the archive for your platform and extract it.

*`<version>` is the release tag (e.g. `v1.0.0`) or `nightly` for development builds.*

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
For CHD, build from source with CGO (see [building from source](#building-from-source)).

### Quick start

Serve a directory (Linux/macOS):
```bash
$ udpfsd -fsroot /path/to/files
```

Windows (PowerShell or cmd):
```powershell
> udpfsd.exe -fsroot C:\path\to\files
```

Or serve a block device image:
```bash
$ udpfsd -bdpath /path/to/image.chd
```

Both options can be used at the same time.

At least one of `-fsroot` or `-bdpath` is required. If you omit both, the server uses the `fsroot` directory in its current working directory as the filesystem root.  
If this directory does not exist, the server prints an error and exits.

### Configuration

udpfsd supports both command-line options and environment variables.  
Environment variable names are the uppercase form of the flag name with hyphens replaced by underscores:

| Environment Variable | Flag | Description |
|---------------------|--------------------|-------------|
| `FSROOT` | `-fsroot` | Root directory to serve files from (default: `./fsroot`) |
| `BDPATH` | `-bdpath` | Path to block device/image to serve |
| `PORT` | `-port` | UDP port for discovery and data (default: 62966) |
| `BIND` | `-bind` | Address and port for data connection, e.g. `0.0.0.0:62966` or `192.168.1.1:0` (default: `:0` = any port) |
| `SECTOR_SIZE` | `-sector-size` | Sector size for block device in bytes (default: 512) |
| `RO` | `-ro` | Serve in read-only mode |
| `FOLLOW_SYMLINKS` | `-follow-symlinks` | Let symlinks under `-fsroot` point anywhere on the host. By default a path that leaves `-fsroot` through a symlink is refused (links that stay inside still work) |
| `V1_ALLOW_PUBLIC` | `-v1-allow-public` | v1 only: also answer public ip addresses. By default v1 answers private, loopback, link-local and `100.64.0.0/10` addresses only, since it has no handshake and a spoofed request can make it send data to someone else. Use `-v2` for internet access |
| `WRITABLE` | `-writable` | Folders (comma-separated, relative to `-fsroot`) that clients may write to, e.g. `VMC,nhddl`. Everything else is then read-only. Unset: the whole root is writable |
| `VMC_HISTORY` | `-vmc-history` | Versions of each memory card in `VMC/` to keep in `.vmc-history/<card>/` under the FS root. The server copies a card there before a client opens it for writing, unless it hasn't changed since the last copy. To undo a bad session, restore a version with the admin API or copy it back over the card. 0 (default) turns it off |
| `ADMIN_API` | `-admin-api` | Address for the JSON admin API, e.g. `192.168.90.88:8090`. Empty (default) turns it off |
| `ADMIN_TOKEN_FILE` | `-admin-token-file` | File holding a nonempty bearer token. Required on every address when the admin API is enabled |
| `VMC_TEMPLATE` | `-vmc-template` | Card in `VMC/` to copy when a client opens a missing per-game card (`VMC/<title ID>_<slot>.bin`), e.g. `shared.bin`. NHDDL gives each network game its own card this way. Empty (default) turns it off |
| `MAX_DEVICES` | `-max-devices` | v2 with a shared (`*`) key: the key works for the first N consoles that connect with it, and is refused from any other afterwards (default: 0 = no limit) |
| `DEVICES_FILE` | `-devices-file` | v2 with `-max-devices`: file the server keeps those consoles in, one MAC per line. Delete a line to forget one |
| `AUTH_FAIL_LIMIT` | `-auth-fail-limit` | v2 with `-keys`: refused connection attempts from one IP address within a minute before it is ignored (default: 10, negative = never). An address with a live session is never ignored |
| `AUTH_LOCKOUT` | `-auth-lockout` | v2 with `-keys`: how long such an address is ignored (default: 10m) |
| `VERBOSE` | `-verbose` | Enable verbose output. With `LOG_LEVEL` unset, also logs at debug level |
| `LOG_FORMAT` | `-log-format` | `text` (default: `key=value` fields) or `json` (one JSON object per line, for log collectors) |
| `LOG_LEVEL` | `-log-level` | Lowest level logged: `debug`, `info` (default), `warn` or `error` |
| `METRICS` | `-metrics` | Enable server statistics logging |
| `METRICS_PERIOD` | `-metrics-period` | Metric logging period in Go time.Duration format (default: 1m) |
| `NO_COMPRESSION` | `-no-compression` | Disable transparent decompression for CHD/CSO/ZSO (enabled by default) |
| `COMPRESSION_CACHE_SIZE` | `-compression-cache-size` | Number of cached blocks per file (default: 32) |
| `PEER_TIMEOUT` | `-peer-timeout` | Time before inactive peer gets removed in Go time.Duration format (default: 1h) |

### Logs and metrics

Logs are structured (Go's `log/slog`): every line has a time, a level, a
message and fields such as `component` (`fs`, `udpfsd2`, ...), `session`,
`device`, `path` and `err`. Set `LOG_FORMAT=json` to get one JSON object
per line for Vector, Datadog, Loki and similar collectors.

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
- **Files:** `udpfsd.vmc.cards_created`, `udpfsd.vmc.history_saved` and `udpfsd.fs.open_refused`.
- **Per session:** the transport metrics that `DOGSTATSD_ADDR` also sends, with `session` and `peer` attributes: `udpfsd.srtt_ms`, `udpfsd.cwnd`, `udpfsd.loss_ratio`, `udpfsd.queue_depth`, `udpfsd.request_ms`, `udpfsd.retransmits`, `udpfsd.tx_bytes`, `udpfsd.stall` and `udpfsd.rebinds`, and the PS2's own counters as `ps2.client.*`.

`DOGSTATSD_ADDR` (a DogStatsD `host:port`) still works, alone or together
with OTLP.

### Admin API

The JSON admin API is off by default. Set `-admin-api` to a listen
address and `-admin-token-file` to a file containing the bearer token.
You can use any listen address, including loopback. The token file is
required on every address. The server trims surrounding whitespace and
refuses to start if the token is empty.

```bash
udpfsd -fsroot /mnt/files -v2 -admin-api 192.168.90.88:8090 -admin-token-file /path/to/token
```

Send `Authorization: Bearer <token>` on every request. A missing or
incorrect token returns `401`.

- `GET /api/v1/sessions` lists live v2 sessions, their files and transport
  stats. It returns `404` on the v1 server.
- `GET /api/v1/cards` lists the cards in `VMC/`, their sizes, last write
  times, whether they are open and their saved versions, newest first.
- `POST /api/v1/cards/{card}/restore` restores the saved version named
  in the JSON body. Restore is the only write action.

```bash
api=http://192.168.90.88:8090/api/v1
token=$(cat /path/to/token)
curl -H "Authorization: Bearer $token" "$api/sessions"
curl -H "Authorization: Bearer $token" "$api/cards"
curl -X POST -H "Authorization: Bearer $token" -H 'Content-Type: application/json' \
  --data '{"version":"20260301-120000.bin"}' "$api/cards/a.bin/restore"
```

A card list can look like this.

```json
{
  "cards": [
    {
      "name": "a.bin",
      "size": 8388608,
      "modified": "2026-03-01T13:00:00Z",
      "open": false,
      "versions": [
        {"name": "20260301-120000.bin", "size": 8388608, "modified": "2026-03-01T12:00:00Z"}
      ]
    }
  ]
}
```

A successful restore returns `200` with the updated card under `card`.
A bad request body returns `400`. An unknown card or version returns
`404`. An open card or read-only share returns `409`. Other restore
errors return `500`.

A restore saves the current card as a new version first, even with
history off, so you can undo the restore. The server logs each restore.
With v2, a session keeps its cards open until it ends, which can be up
to `-peer-timeout` after the console goes quiet.

The API uses plain HTTP. Keep it on a trusted network. It is meant for
server-to-server calls, for example from a Cloudflare Worker over
Workers VPC.

### Limitations

- Only one client may have a given file open for writing at a time.  
  While a file is open for writing, other clients cannot open that file for reading or writing.

### Examples

```bash
# Serve files from a specific directory in read-only mode
$ FSROOT=/mnt/files RO=1 udpfsd
$ udpfsd -fsroot /mnt/files -ro

# Serve without compression disabled and verbose logging (default is compression enabled)
$ FSROOT=/path/to/files NO_COMPRESSION=0 VERBOSE=1 udpfsd
$ udpfsd -fsroot /path/to/files -no-compression -verbose

# Explicitly disable compression:
$ FSROOT=/path/to/files COMPRESSION=0 VERBOSE=1 udpfsd
$ udpfsd -fsroot /path/to/files -no-compression

# Bind to specific interface with read-only mode, serving both directory and block device
$ BDPATH=/mnt/exfat.img FSROOT=/shared BIND=192.168.1.100 RO=1 udpfsd
$ udpfsd -bdpath /mnt/exfat.img -fsroot /shared -bind 192.168.1.100 -ro


# Use environment variables instead of command-line arguments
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

- [UDPRDMA Protocol](https://github.com/rickgaiser/neutrino/blob/726c22cfa42287cff37d0bcc20d1e0148805632c/iop/udpfs/UDPRDMA.md)
- [UDPFS Protocol](https://github.com/rickgaiser/neutrino/blob/726c22cfa42287cff37d0bcc20d1e0148805632c/iop/udpfs/UDPFS.md)
- [Wireshark dissector](docs/wireshark/)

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

To build all release targets (Linux, macOS and Windows, multiple architectures), run `make` from the repository root. Binaries are written to `build/`.

## Troubleshooting

Common issues and fixes. Run the server with `-verbose` to see more detail about discovery and errors in the server logs.

- **"failed to initialize filesystem"**: the server exits with this when `-fsroot` is not a directory or `-bdpath` cannot be opened. Check that paths exist, that the user has read access (and write access if not using `-ro`), and that the block device or image file is not in use elsewhere.

- **CHD not working**: pre-built binaries do not include CHD support. Build from source with CGO and libchdr (see [Building from source](#building-from-source)).

- **Client can't connect**: make sure the server discovery port (default 62966) is open in your firewall and that `-bind` matches an 
interface the client can reach. If required, set the port in the `-bind` argument (e.g. `-bind :41233`).

- **"Wrong packet type 2 (expected 0/DISCOVERY)"** (in server logs): the client is probably on an older Neutrino (before v1.8.0-13) with an incompatible UDPFS protocol. Upgrade to the latest Neutrino. This also happens when the client sends data to the discovery port by mistake, so check that the client is not configured to use the discovery port for data.

- **Client timeouts / "got unexpected sequence number"** (in server logs): if the server has multiple interfaces on the same network (e.g., wired and Wi-Fi), the client can receive duplicate packets or bind to the wrong interface. Bind the data connection to a single interface with `-bind` and that interface’s IP (e.g. `-bind 192.168.1.100` or `BIND=192.168.1.100`). Run the server with `-verbose` to see these messages when the client times out.

## License

See [LICENSE](LICENSE).

## Credits

- Rick Gaiser for [Neutrino](https://github.com/rickgaiser/neutrino) and UDPFS
