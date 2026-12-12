# NHDDL — a PS2 launcher for Neutrino

<p align="center">
  <img src="img/logo/logo.png">
</p>

NHDDL is a Neutrino launcher that scans MMCE, APA or _FAT/exFAT-formatted_ BDM devices for ISO files,
lists them and boots selected ISO via Neutrino.  

It displays visual Game ID to trigger per-title settings on the Pixel FX line of products and triggers per-title memory cards on SD2PSX and MemCard PRO2.

Note that this not an attempt at making a Neutrino-based Open PS2 Loader replacement.  
Since NHDDL only launches Neutrino, PADEMU, IGR, IGS and other features supported by OPL are _out-of-scope_ unless they are implemented in Neutrino.

This fork adds, on top of upstream NHDDL:
- **Cheats:** a per-title cheat picker for OPL-format `CHEATS/<title ID>.cht` files, applied through Neutrino's cheat engine. Codes with "widescreen" in their name are on by default, and cheats made for a different release of the game (for example `(v1.03)` codes on a `(v3.00)` ISO) are not offered.
- **Per-game memory cards** for UDPFS titles: `VMC/<title ID>_0.bin`, made from the shared `mc0` card. See the main README.
- **A launch record,** `nhddl/launch-args.txt`. See [below](#launch-argstxt).

The logo is drawn by `img/logo/make_logo.py` and embedded in `include/ui/icons.h`.

## Usage

### Title list controls

 - Press **Up** on the d-pad to select the **previous title** in the list
 - Press **Down** on the d-pad to select the **next title** in the list
 - Press **L1** to switch to the **previous page** or go to the **start of the list**
 - Press **R1** to switch to the **next page** or go to the **end of the list**

### Important notes

NHDDL requires a full [Neutrino](https://github.com/rickgaiser/neutrino) installation to be present at one of the following paths:
- `<NHDDL launch directory>/neutrino.elf` (__might be case-sensitive__ depending on device)
- `massX:/neutrino/neutrino.elf` (BDM devices, if any of BDM modes are enabled)
- `hdd0:/<OPL partition>/neutrino/neutrino.elf` (APA device, if HDL mode is enabled)  
  `OPL partition` is read from `hdd0:__common/OPL/conf_hdd.cfg`, with `+OPL` or `__common/OPL` used as a fallback
- `mmceX:/neutrino/neutrino.elf` (MMCE devices, will work even if MMCE mode is _not_ enabled unless MX4SIO mode is set)
- `mcX:/APPS/neutrino/neutrino.elf` (memory cards, __case-sensitive__)
- `mcX:/NEUTRINO/NEUTRINO.ELF` (SAS-compliant path on memory cards, __case-sensitive__)
- `mcX:/NEUTRINO/neutrino.elf` (SAS-compliant path on memory cards, __case-sensitive__)

By default, NHDDL tries to initialize all supported devices. You can override this behavior and reduce initialization times by setting specific mode in launcher configuration file.  
See [this](#launcher-configuration-file) section for details on `nhddl.yaml`.  

On startup, NHDDL attempts to detect its launch device from the ELF path and initializing only the necessary drivers for that device type.  
It then searches for `nhddl.yaml` in the same directory or `/nhddl/nhddl.yaml` on that device.  
If no configuration file is found, NHDDL defaults to loading all supported devices except MX4SIO.

If Neutrino is running from a virtual memory card on an MMCE device, NHDDL will not mount the per-game virtual memory card.

**Do not plug in any BDM storage devices while running NHDDL!**  
Doing so might crash NHDDL and/or possibly corrupt the files on your target device due to how BDM drivers work.

#### Manual installation

To use NHDDL:
- Get the [latest `nhddl.elf`](https://github.com/pcm720/nhddl/releases)
- Copy `nhddl.elf` to your memory card or storage device wherever you want.
- _Additional step if you need only some of the available modes or MX4SIO support_:  
  1. Modify `nhddl.yaml` [accordingly](#launcher-configuration-file) and copy it next to `nhddl.elf`.  
  See notes on [the configuration file](#launcher-configuration-file) for more information
  2. When loading NHDDL from APA or BDM, there is no reliable way to get modes from `nhddl.yaml`.  
  You can [rename the ELF](#forcing-a-specific-mode-via-the-nhddl-elf-file-name) to force a specific mode
- Get the [latest Neutrino release](https://github.com/rickgaiser/neutrino/releases)
- Copy Neutrino folder to the root of your PS2 memory card or your storage device. 

#### Save Application System PSU

You can also get NHDDL as an easy-to-use PSU package [here](https://pcm720.github.io/nhddl-psu/).  
To install it:
- Copy generated `nhddl.psu` to your USB drive
- Open wLaunchELF on your PS2
- Choose your USB device and copy `nhddl.psu`
- Go back and open your memory card (`mc0` or `mc1`)
- Open file menu and select `psuPaste`
- Get the [latest Neutrino release](https://github.com/rickgaiser/neutrino/releases)
- Copy Neutrino folder to the root of your PS2 memory card or your storage device. 

This will install NHDDL to your memory card along with the PS2 Browser icon.
 
Updating `nhddl.elf` is as simple as replacing `nhddl.elf` with the latest version.

### Supported modes

#### ATA (MBR/GPT-formatted HDD with exFAT partition)

To skip all other devices, `mode: ata` must be present in `nhddl.yaml`.

#### MX4SIO

MX4SIO support requires explicit configuration due to conflicts with memory cards and MMCE devices.  
`mode: mx4sio` must be present in `nhddl.yaml` for MX4SIO to be enabled.

Note that __MMCE devices will not be available__ when this mode is enabled, regardless of how it's configured.

#### USB

Using more than one USB mass storage device at the same time is not recommended.
To skip all other devices, `mode: usb` must be present in `nhddl.yaml`.

#### UDPFS

To skip all other devices, `mode: udpfs` must be present in `nhddl.yaml`.

UDPFS module requires PS2 IP address to work.  
NHDDL attempts to retrieve PS2 IP address from the following sources, in order:
- `udpfs_ip` flag in `nhddl.yaml` (an address, or `dhcp`)
- `SYS-CONF/IPCONFIG.DAT` on the memory card (usually created by w/uLaunchELF via `MISC/Configure/Network Settings...`)
- DHCP, when neither is set

With DHCP, the PS2 keeps its leased address until the next IOP reboot and does not renew the lease.
A DHCP reservation for the PS2's MAC address on your router keeps the address stable.
NHDDL passes its leased address to Neutrino (`-ip=`), so Neutrino's `ip=dhcp` configs reuse it instead of
running DHCP again after each IOP reboot. This needs the ps2-netplay Neutrino loader and `udpfs_ioman`.

##### A server outside your network

By default the PS2 finds the UDPFS server by broadcast, which only works on the same network.
To use a server on another subnet or across the internet, set in `nhddl.yaml`:
- `udpfs_server`: the server's address or host name, optionally with `:port` (the server's data port,
  62977 by default): `203.0.113.7`, `ps2.example.com` or `ps2.example.com:62977`. A host name is looked
  up with the DNS server from the DHCP lease (or `udpfs_dns`) every time the PS2 connects, so a server
  whose address changes only needs its DNS record updated.
- `udpfs_key`: this PS2's key, if the server requires one (`udpfsd -keys`). The server's key file ties it
  to the network adapter's MAC address, or to any device (a `*` line). Treat it like a password.
- with a static `udpfs_ip`, also `udpfs_mask` and `udpfs_gw` (your router), and `udpfs_dns` for a host
  name in `udpfs_server`. DHCP gets all three from the lease; `udpfs_dns` replaces the lease's DNS server.

NHDDL passes all of this on to Neutrino (`-ip=` with the route and DNS server, `-server=`, `-key=`), so the Neutrino config files
need no changes. This needs the ps2-netplay Neutrino loader and UDPFS modules, and a v2 server.

Make sure to set the IP address (or `ip=dhcp`) in Neutrino config files (as of Neutrino 1.8.0, `config/bsd-udpfs.toml`).  
Consult Neutrino documentation for more details.

##### Playing a network game away from the server

`Copy to this PS2` in a network game's options copies the game to the first local drive (ATA, USB, MX4SIO or iLink), into `CD/` if the game is in `CD/` on the server and into `DVD/` otherwise.
A `.chd`, `.zso` or `.cso` image is copied as the plain ISO the server serves, so it needs the full ISO's space on the drive.

- The copy goes to `<name>.iso.part` and is renamed when it's done. NHDDL doesn't list `.part` files.
- A stopped copy (Triangle, or the server going away) picks up where it left off the next time.
- NHDDL reserves the whole file before it starts and refuses up front when the drive has no room (or the game is over FAT32's 4 GiB file limit).
- The copy is checked against the SHA-256 the server reports for the game (`/.udpfs-sha256/<path>`, needs a recent udpfsd).
- The game's memory card is copied along with it, to `VMC/<game ID>_0.bin` next to the drive's `mc0` card (or to `VMC/` when the drive has no `mc0`). An existing card on the drive is kept. Saves made offline are not copied back to the server.

A game that is on the server and on the drive (same game ID and file name) shows once with an `[on this PS2]` mark, and starts from the drive.
`Delete from this PS2` removes the local copy and keeps the server's (and the card on the drive).
When the server can't be reached, network games are greyed out and won't start.

Recommended UDPFS server implementations:
- [udpfsd](https://github.com/pcm720/udpfsd) by pcm720
  - More optimized for unattended server and router installations
  - Supports multiple PS2 consoles at a time
  - Does not require Python
- [udpfs-server](https://github.com/rickgaiser/neutrino) by Maximus32
  - Reference Python implementation

#### iLink

iLink support requires explicit configuration.
`mode: ilink` must be present in `nhddl.yaml` for iLink to be enabled.

#### MMCE (SD2PSX, MemCard PRO2)

To skip all other devices, `mode: mmce` must be present in `nhddl.yaml`.

#### HD Loader (APA-formatted HDD with HDL partitions)

Note that HDL backend **does not support** VMCs and virtual HDDs.  
Cover art, `nhddl.yaml` title options will be loaded from the OPL partition set in
`hdd0:__common/OPL/conf_hdd.cfg`, with `+OPL` or `__common/OPL` used as a fallback.

To skip all other devices, `mode: hdl` must be present in `nhddl.yaml`.
However, due to how device modules are initialized, this will not improve the initialization times.

### Storing ISO (MMCE, BDM backends)

ISOs can be stored almost anywhere on the storage device, but no more than 5 directories deep.  
For example, ISOs stored in `DVD/A/B/C/D` will be scanned and added to the list, but ISOs stored in `DVD/A/B/C/D/E` will be ignored.  

Furthermore, directories that start with `.`, `$` and the following directories are ignored to speed up the scanning process:
 - `nhddl`
 - `APPS`
 - `ART`
 - `CFG`
 - `CHT`
 - `LNG`
 - `THM`
 - `VMC`
 - `XEBPLUS`
 - `MemoryCards`

### Displaying cover art

NHDDL uses the same file naming convention and file format used by OPL.  
Just put **140x200 PNG** files named `<title ID>_COV.png` (e.g. `SLUS_200.02_COV.png`) into the `ART` directory on the root of your device.  
If unsure where to get your cover art from, check out the latest version of [OPL Manager](https://oplmanager.com).

### Passing arguments

Similar to Neutrino, NHDDL supports receiving launcher options from `argv` in the `-<arg>=<value>` format.  
Be aware that passing any argument will cause NHDDL to completely skip loading launcher configuration files from any device.  

For example, to initialize NHDDL with UDPFS mode, you can run `nhddl.elf` with `-mode=udpfs` and `-udpfs_ip=192.168.1.6`.  

When `-mode=` is provided, NHDDL initializes the UI first, then loads modules according to the specified mode before scanning for titles.

Add `-noinit` to skip IOP module initialization entirely. Use this only when your bootloader or launcher has already loaded all required device drivers for the specified mode.

See [this file](examples/nhddl.yaml) for a list of all supported arguments and their possible values.

### Forward Boot Mode

When NHDDL is launched with both `-mode=<type>` and `-dvd=<path_to_iso>` arguments, it enters **forward boot mode**, which bypasses the UI entirely and directly launches Neutrino. In this mode:

- Device drivers for the specified mode are initialized automatically
- The target image is located and launched without user interaction
- Use `-noinit` only if your launcher already has the required modules loaded (see [Passing arguments](#passing-arguments))

This behavior allows custom bootloaders or automated scenarios to skip the launcher interface entirely.

### Forcing a specific mode via the NHDDL ELF file name

When loading NHDDL from APA or BDM without argument support, you can add a postfix to the ELF filename to force a specific mode:
- `nhddl-ata.elf` — force ATA mode
- `nhddl-mmce.elf` — force MMCE mode
- `nhddl-hdl.elf` — force HDL mode
- `nhddl-udpfs.elf` — force UDPFS mode
- `nhddl-usb.elf` — force USB mode
- `nhddl-ilink.elf` — force iLink mode
- `nhddl-m4s.elf` — force MX4SIO mode

NHDDL will only initialize the mode specified in the file name and respect all other options from `nhddl.yaml` on the storage device.
When forcing UDPFS mode, make sure you've configured `SYS-CONF/IPCONFIG.DAT` on your memory card.

## Configuration files

NHDDL uses YAML-_like_ files to load and store its configuration options.

### Launcher configuration file

Launcher configuration is read from the `nhddl.yaml` file.

Configuration file is loaded from one of the following paths:
- `<NHDDL launch directory>/nhddl.yaml` (__might be case-sensitive__ depending on device)
- `massX:/nhddl/nhddl.yaml` (BDM devices, if any of BDM modes are enabled)
- `hdd0:/<OPL partition>/nhddl/nhddl.yaml` (APA device, if HDL mode is enabled)  
  `OPL partition` is read from `hdd0:__common/OPL/conf_hdd.cfg`, with `+OPL` or `__common/OPL` used as a fallback
- `mmceX:/nhddl/nhddl.yaml` (MMCE devices, will work even if MMCE mode is _not_ enabled unless MX4SIO mode is set)
- `mcX:/APP_NHDDL/nhddl.yaml` (memory cards, __case-sensitive__)

This file is _completely optional_ and must be used only to force video mode in NHDDL UI or set NHDDL device mode.  
By default, default video mode is used and all BDM devices are used to look for ISO files.

To disable a flag, you can just comment it out with `#`.

See [this file](examples/nhddl.yaml) for an example of a valid `nhddl.yaml` file and a list of all supported arguments and possible values.

### Additional configuration files on storage device

NHDDL stores and looks for ISO-related config files in `nhddl` directory in the root of your BDM drive.  

#### `lastTitle.bin`

This file stores the full path of the last launched title and is used to automatically navigate to it each time NHDDL starts up.  
This file is created automatically.

#### `cache.bin`

Contains title ID cache for all ISOs located during the previous launch, making building ISO list way faster.  
This file is also created automatically, one per device.

#### `launch-args.txt`

Written at every launch, on the device of the launched title. It lists the arguments passed to Neutrino (with the UDPFS key hidden) and how many of the 256 bytes they use, the paths passed in `nhddl-launch.toml`, which memory card the launch used (and why, when it fell back to the shared card), and how many cheat codes were applied (or why none were).

#### `nhddl-launch.toml`

Written next to `neutrino.elf` (in `config/` and in the folder itself) at every launch and passed to Neutrino with `-cfg`. It holds the title's ISO and memory card paths (`default_dvd`, `default_mc0`, `default_mc1`) and its cheats. Do not edit it: it is replaced each time.

#### Argument files

These files store arbitrary arguments that are passed to Neutrino on title launch.  
Arguments stored in those files __are passed to `neutrino.elf` as-is__.

The PS2 kernel passes at most 256 bytes of arguments to a program. With more, the launch stops on a black screen before Neutrino starts.  
To stay under it, NHDDL passes the ISO and memory card paths (`dvd`, `mc0`, `mc1`) in `nhddl-launch.toml` instead of on the command line. Everything else, including `-bsd`, `-qb` and the UDPFS network settings, is still on the command line, so keep other arguments short. `launch-args.txt` shows how many bytes the last launch used.

_For a list of valid arguments, see Neutrino README._

Example of a valid argument file:
```yaml
# All flags are passed to neutrino as-is for future-proofing, comments are ignored
gc: 2
mc0: /memcard0.bin # all file paths must be relative to device root, the actual mountpoint will be added automatically
$mc1: /VMC/memcard1.bin # this argument is disabled
# Arguments that don't have a value
# Empty values are treated as a simple flag
dbc:
logo:
```

To be able to parse those arguments and allow you to dynamically enable or disable them in UI,  
NHDDL uses a dollar sign (`$`) to mark arguments as enabled or disabled by default.  
Only enabled arguments get passed to Neutrino.

NHDDL supports two kinds of argument files:

#### global.yaml

Arguments stored in `nhddl/global.yaml` are applied to every ISO by default.

#### ISO-specific files

Arguments stored in `nhddl/<ISO name>.yaml` are applied to every ISO that starts with `<ISO name>`.  

NHDDL can create this file automatically when title compatibility modes are modified and saved in UI.

#### Example of directory sturcture on BDM device

```
ART/ # cover art, optional
  |
  - SLUS_200.02_COV.png
nhddl/
  |
   - lastTitle.bin # created automatically
   - cache.bin # created automatically
   - launch-args.txt # written at every launch
   - global.yaml # optional argument file, applies to all ISOs
   - nhddl.yaml # NHDDL options, applied after initialization is complete
   - Silent Hill 2.yaml # optional argument file, applies only to ISOs that start with "Silent Hill 2"
CD/
  |
   — Ridge Racer V.iso
DVD/
  |
   - Silent Hill 2.iso
   - TimeSplitters.iso
```

## UI screenshots

<details>
    <summary>Title list</summary>
    <img src="img/titles.png">
</details>
<details>
    <summary>Title options</summary>
    <img src="img/options1.png">
    <img src="img/options2.png">
</details>
