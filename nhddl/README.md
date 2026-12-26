# NHDDL — a PS2 launcher for Neutrino

<p align="center">
  <img src="img/logo/logo.png">
</p>

This is a fork of [pcm720's NHDDL](https://github.com/pcm720/nhddl) and part of [ps2-udpfs-wan](../README.md). To install it and play games from a server, follow the [quick start](../docs/QUICKSTART.md). This page is the reference for NHDDL itself.

NHDDL is a Neutrino launcher that scans MMCE, APA or _FAT/exFAT-formatted_ BDM devices for ISO files,
lists them and boots selected ISO via Neutrino.  

It displays visual Game ID to trigger per-title settings on the Pixel FX line of products and triggers per-title memory cards on SD2PSX and MemCard PRO2.

Note that this not an attempt at making a Neutrino-based Open PS2 Loader replacement.  
Since NHDDL only launches Neutrino, PADEMU, IGR, IGS and other features supported by OPL are _out-of-scope_ unless they are implemented in Neutrino.

This fork adds, on top of upstream NHDDL:
- **UDPFS v2:** games from a server at home or over the internet, with keys and a list of servers. See [below](#udpfs).
- **Cheats:** a per-title cheat picker for OPL-format `CHEATS/<title ID>.cht` files, applied through Neutrino's cheat engine. Codes with "widescreen" in their name are on by default, and cheats made for a different release of the game (for example `(v1.03)` codes on a `(v3.00)` ISO) are not offered. See [Cheats](../docs/CHEATS.md).
- **Per-game memory cards** for UDPFS titles: `VMC/<title ID>_0.bin`, made from the shared `mc0` card. Saves on the server and on the PS2's drive are kept the same. See [Memory cards](../docs/MEMORY-CARDS.md).
- **PS1 games** from a UDPFS server, started in POPS. See [below](#ps1-games).
- **A launch record,** `nhddl/launch-args.txt`. See [below](#launch-argstxt).
- **Copies of network games** on the PS2's drive. See [below](#playing-a-network-game-away-from-the-server).
- **Play time and recent games,** if the server records them.
- **Updates of the ps2sync boot program.** See [ps2sync](../docs/PS2SYNC.md#updating-the-boot-program).

The logo is drawn by `img/logo/make_logo.py` and embedded in `include/ui/icons.h`.

## Usage

### Title list controls

 - Press **Up** on the d-pad to select the **previous title** in the list
 - Press **Down** on the d-pad to select the **next title** in the list
 - Press **L1** to switch to the **previous page** or go to the **start of the list**
 - Press **R1** to switch to the **next page** or go to the **end of the list**
 - Press **Cross** or **Circle** to **start** the selected title
 - Press **Triangle** to open the **title options** (PS1 games have none)
 - Press **Select** to switch between name order, recently played and [PS1 games](#ps1-games), if the server has them
 - Press **Start** to **exit**

### Title options controls

 - Press **Cross** or **Circle** to change the selected option or open its list
 - Press **L1** or **R1** to switch between the options, the launch arguments and the cheats
 - Press **Start** to **save** the options for this title
 - Press **Square** to **start** the title without saving the options
 - Press **Triangle** to go back without saving

### Important notes

NHDDL requires the full Neutrino from the same release of this repo (`neutrino/` with `modules/` and `config/`), not upstream's [Neutrino](https://github.com/rickgaiser/neutrino), to be present at one of the following paths:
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
If no configuration file is found, NHDDL defaults to loading all supported devices except MX4SIO and iLink.

If Neutrino is running from a virtual memory card on an MMCE device, NHDDL will not mount the per-game virtual memory card.

**Do not plug in any BDM storage devices while running NHDDL!**  
Doing so might crash NHDDL and/or possibly corrupt the files on your target device due to how BDM drivers work.

#### Manual installation

To use NHDDL:
- Get `ps2-udpfs-wan-<version>.zip` from [this repo's releases](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases). It has NHDDL (`nhddl-v2.elf`) and Neutrino together in `ps2/neutrino/`.
- Copy the `neutrino` folder to the root of your storage device or PS2 memory card.
- _Additional step if you need only some of the available modes or MX4SIO support_:  
  1. Modify `nhddl.yaml` [accordingly](#launcher-configuration-file) and copy it next to `nhddl-v2.elf`.  
  See notes on [the configuration file](#launcher-configuration-file) for more information
  2. When loading NHDDL from APA or BDM, there is no reliable way to get modes from `nhddl.yaml`.  
  You can [rename the ELF](#forcing-a-specific-mode-via-the-nhddl-elf-file-name) to force a specific mode

To update, replace the whole folder except your `nhddl.yaml`. NHDDL and Neutrino have to be from the same release. [ps2sync](../docs/PS2SYNC.md) can do this from the server.

The PSU package and `nhddl.elf` from upstream NHDDL can't use a v2 server.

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
running DHCP again after each IOP reboot.

##### A server outside your network

By default the PS2 finds the UDPFS server by broadcast, which only works on the same network.
To use a server on another subnet or across the internet, set in `nhddl.yaml`:
- Set `udpfs_server` to an IPv4 address or host name, or to a comma-separated list of up to four entries.
  Each entry can include `:port` (the data port defaults to 62977). For example, set
  `udpfs_server: 192.168.1.10, ps2.example.com:62977` to try the LAN address first.
  NHDDL uses the first server that answers. It looks up host names using the DNS server from DHCP or `udpfs_dns`.
- `udpfs_servers`: the same list, read before `udpfs_server`. Use it when an older ps2sync also reads this
  file and needs `udpfs_server` to stay a single entry (see [docs/WAN.md](../docs/WAN.md)).
  If it is empty or longer than 159 characters, NHDDL and ps2sync use `udpfs_server` instead.
- `udpfs_key`: this PS2's key, if the server requires one (`udpfsd -keys`). The server's key file ties it
  to the network adapter's MAC address, or to any device (a `*` line). Treat it like a password.
- with a static `udpfs_ip`, also `udpfs_mask` and `udpfs_gw` (your router), and `udpfs_dns` for a host
  name in `udpfs_server`. DHCP gets all three from the lease. Set `udpfs_dns` to override the lease's DNS server.

NHDDL passes the PS2 address with its route and DNS server (`-ip=`), the selected endpoint (`-server=`),
and the key (`-key=`) to Neutrino, so `nhddl.yaml` is the only file to set up. The exception is a static `udpfs_ip` without
`udpfs_server` and `udpfs_key`: NHDDL uses that address itself, but the game gets one from DHCP unless you also set it as `ip=`
in Neutrino's `config/bsd-udpfs.toml`.

See [Playing over the internet](../docs/WAN.md) for the server's side.

##### Play time and recent games

If your UDPFS server serves `nhddl/plays.txt`, press Select in the title list to switch between Name and Recent order.
If the server has `POPS/POPSTARTER.ELF`, Select also shows its [PS1 games](#ps1-games).
Recent puts the most recently played titles first and keeps titles without play history in alphabetical order.
A title's total play time and last played date in UTC appear under its cover art and in its title options.
Each tower on the startup screen is a game you've played, taller the longer you've played it. Without play history, the towers are random.
If the summary is unavailable, the title list and title options work as before.

##### Playing a network game away from the server

`Copy to this PS2` in a network game's options copies the game to the first local drive (ATA, USB, MX4SIO or iLink), into `CD/` if the game is in `CD/` on the server and into `DVD/` otherwise.
A `.chd`, `.zso` or `.cso` image is copied as the plain ISO the server serves, so it needs the full ISO's space on the drive.

- The copy goes to `<name>.iso.part` and is renamed when it's done. NHDDL doesn't list `.part` files.
- A stopped copy (Triangle, or the server going away) picks up where it left off the next time.
- NHDDL reserves the whole file before it starts and refuses up front when the drive has no room (or the game is over FAT32's 4 GiB file limit).
- The copy is checked against the SHA-256 the server reports for the game (`/.udpfs-sha256/<path>`, needs a recent udpfsd).
- The game's memory card is copied along with it, to `VMC/<game ID>_0.bin` next to the drive's `mc0` card (or to `VMC/` when the drive has no `mc0`). An existing card on the drive is kept. After that, NHDDL [keeps both cards the same](../docs/MEMORY-CARDS.md#saves-on-the-server-and-on-the-ps2s-drive), so saves made offline go back to the server.

A game that is on the server and on the drive (same game ID and file name) is listed twice, and the drive's copy has an `[on this PS2]` mark.
Each copy starts from its own device with that device's settings and its copy of the memory card. NHDDL selects the one you played last.
`Delete from this PS2` removes the local copy and keeps the server's (and the card on the drive).
When the server can't be reached, network games turn amber and won't start.

##### Servers

The NHDDL in this repo's releases needs [udpfsd from this repo](../udpfsd/README.md) with `-v2`. It doesn't work with these two servers, which only speak UDPFS v1:
- [udpfsd](https://github.com/pcm720/udpfsd) by pcm720, which this repo's server is a fork of
- [udpfs-server](https://github.com/rickgaiser/neutrino) by Maximus32, the reference Python implementation

An NHDDL built without `NEUTRINO_IOP_DIR` uses the v1 modules in `iop/udpfs` and works with those two instead. See [Building](../docs/BUILDING.md#ps2-programs).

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
 - `neutrino`
 - `APPS`
 - `ART`
 - `CFG`
 - `CHT`
 - `LNG`
 - `THM`
 - `VMC`
 - `XEBPLUS`
 - `MemoryCards`
 - `bbnl`
 - `EMBER`

### PS1 games

If a UDPFS device has `POPS/POPSTARTER.ELF`, NHDDL lists each `POPS/*.VCD` in its own view and starts it with POPStarter. The list is read when the view is first opened.  
Before each start, NHDDL looks at the first PS2 memory card for POPStarter's drivers (`POPSTARTER/usbd.irx` and `usbhdfsd.irx`), and copies them from the same folder in `POPS` if they are missing. It asks before it replaces different ones.  
It also writes the PS2's address, the server's address and the `udpfs_key` to `POPSTARTER/UDPFS.CFG` on that card if they changed. The key isn't encrypted there.  
NHDDL then resets the IOP and starts POPStarter as `mass:/POPS/XX.<name>.ELF`. The drivers it loads from the card make the server that drive.  
The game ID is only shown on the screen. It isn't sent to a memory card device, because switching to another card would leave POPStarter without its drivers.  
See [PS1 games](../docs/PS1.md) for the files and the server.

### Displaying cover art

NHDDL uses the same file naming convention and file format used by OPL.  
Just put **140x200 PNG** files named `<title ID>_COV.png` (e.g. `SLUS_200.02_COV.png`) into the `ART` directory on the root of your device.  
If unsure where to get your cover art from, check out the latest version of [OPL Manager](https://oplmanager.com).

### Passing arguments

Similar to Neutrino, NHDDL supports receiving launcher options from `argv` in the `-<arg>=<value>` format.  
Be aware that passing any argument will cause NHDDL to completely skip loading launcher configuration files from any device.  

For example, to initialize NHDDL with UDPFS mode, you can run `nhddl-v2.elf` with `-mode=udpfs` and `-udpfs_ip=192.168.1.6`.  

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
In UDPFS mode without a readable `nhddl.yaml`, the PS2's address comes from `SYS-CONF/IPCONFIG.DAT` on your memory card, or from DHCP.

## Configuration files

NHDDL uses YAML-_like_ files to load and store its configuration options.

### Launcher configuration file

Launcher configuration is read from the `nhddl.yaml` file.

Configuration file is loaded from the first of these paths:
- `<NHDDL launch directory>/nhddl.yaml` (__might be case-sensitive__ depending on device)
- `/nhddl/nhddl.yaml` on the device NHDDL was started from

This file is optional. It sets the video mode of the NHDDL UI, the devices to use and the UDPFS network settings.  
Without it, NHDDL uses the default video mode and looks for ISO files on all devices except MX4SIO and iLink. It always loads the driver of the device it was started from.

To disable a flag, you can just comment it out with `#`.

See [Configuration](../docs/CONFIG.md#nhddlyaml) for all settings and [this file](examples/nhddl.yaml) for an example.

### Additional configuration files on storage device

NHDDL stores and looks for ISO-related config files in `nhddl` directory in the root of your BDM drive.  

#### `lastTitle.bin`

This file stores the full path of the last launched title and is used to automatically navigate to it each time NHDDL starts up.  
This file is created automatically.

#### `cache.bin`

Contains title ID cache for all ISOs located during the previous launch, making building ISO list way faster.  
This file is also created automatically, one per device.

#### `cardsync.txt`

Written on the PS2's drive. It holds the SHA-256 each memory card had when the drive's copy and the server's were last the same, and whether a game may have changed the drive's copy since. Without it, NHDDL asks about every card that differs.

#### `launch-args.txt`

Written at every launch, on the device of the launched title. It lists the arguments passed to Neutrino (with the UDPFS key hidden) and how many of the 16 arguments and 256 bytes they use, the paths passed in `nhddl-launch.toml`, which memory card the launch used (and why, when it fell back to the shared card), and how many cheat codes were applied (or why none were).

#### `nhddl-launch.toml`

Written next to `neutrino.elf` (in `config/` and in the folder itself) at every launch and passed to Neutrino with `-cfg`. It holds the title's ISO and memory card paths (`default_dvd`, `default_mc0`, `default_mc1`) and its cheats. Do not edit it: it is replaced each time.

A title with a `cfg` line of its own in its argument file uses that config instead. NHDDL then passes the paths on the command line and doesn't apply cheats.

#### Argument files

These files store arbitrary arguments that are passed to Neutrino on title launch.  
Arguments stored in those files __are passed to `neutrino.elf` as-is__.

A PS2 program gets at most 16 arguments and 256 bytes of them, counting the path to Neutrino. With more, the launch stops on a black screen before Neutrino starts.  
To stay under it, NHDDL passes the ISO and memory card paths (`dvd`, `mc0`, `mc1`) in `nhddl-launch.toml` instead of on the command line. Everything else, including `-bsd`, `-qb` and the UDPFS network settings, is still on the command line, so keep other arguments few and short. `launch-args.txt` shows how much the last launch used.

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
    <summary>Startup</summary>
    <img src="img/startup.png">
</details>
<details>
    <summary>Title list</summary>
    <img src="img/titles.png">
</details>
<details>
    <summary>PS1 titles</summary>
    <img src="img/ps1-titles.png">
</details>
<details>
    <summary>Title options</summary>
    <img src="img/options.png">
</details>
<details>
    <summary>Copying a game to the PS2</summary>
    <img src="img/copy.png">
</details>
