# UDPFS v2 for PS2: play games from a server, at home or over the internet

This lets a softmodded PS2 with a network connection play games that are stored on your PC or home server. You run a small server program on the PC, and pick a game from a menu (NHDDL) on the PS2.

## What you can do with it

- **Play PS2 games over the network,** from `.iso`, `.zso` and `.cso` files. `.chd` works with the Docker build of the server.
- **Play away from home.** The same setup works over the internet, with a key so that only your PS2s can connect.
- **Keep saves on the server.** Each game gets its own memory card, and the server can keep older versions to go back to.
- **Play offline.** Copy a game to the PS2's drive, and its saves are kept the same on both sides.
- **Use cheats and widescreen patches,** picked from a list for each game.
- **See what you played,** with the play time of each game.
- **Play PS1 games** from the same server, with POPS and POPStarter (which you have to get yourself).
- **Update the PS2's files from the server** with ps2sync, also automatically when the PS2 starts.

## What you need

- A softmodded PS2 that can start an ELF file, for example with wLaunchELF or OSDMenu
- The network adapter for a fat PS2, or a slim with an Ethernet port
- A network cable, or a Wi-Fi bridge
- An internal hard drive with an exFAT partition, a USB drive, a memory card or a microSD memory card (such as a PSxMemCard), for the program files. A slim doesn't need a hard drive.
- A PC or server with Windows, macOS or Linux that stays on while you play
- Your own game images

## What it was tested on

**This project is experimental, so keep backups of your memory cards.**

We tested it on a fat PS2 with the official network adapter and an internal hard drive (PSBBN Definitive with OSDMenu), on a home network and over the internet. Slim PS2s, USB drives, memory cards and microSD memory cards should work but are untested. See [what works without a hard drive](docs/QUICKSTART.md#without-a-hard-drive).

## Quick start

1. Download the server for your PC (`udpfsd-...zip`) and the PS2 files (`ps2-udpfs-wan-...zip`) from the [releases page](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases).
2. Unzip the server and run `start-server.bat` (Windows) or `sh start-server.sh` (macOS, Linux). Allow it on private networks if the firewall asks.
3. Put your games in the `DVD` and `CD` folders of the `games` folder it makes.
4. Copy the `ps2/neutrino` folder to the root of the PS2's drive and rename `nhddl.yaml.example` in it to `nhddl.yaml`.
5. On the PS2, start `neutrino/nhddl-v2.elf` from your launcher and pick a game.

[The full quick start](docs/QUICKSTART.md) has every step, and what to do when something doesn't work.

## Documentation

| Document | What it covers |
|---|---|
| [Quick start](docs/QUICKSTART.md) | From the download to a running game |
| [Troubleshooting](docs/TROUBLESHOOTING.md) | Error messages, logs and how to report a problem |
| [Memory cards](docs/MEMORY-CARDS.md) | A card for each game, older versions, saves on the server and the PS2's drive |
| [PS1 games](docs/PS1.md) | Files you need, setup and limits |
| [Cheats](docs/CHEATS.md) | Cheat files and widescreen patches |
| [Playing over the internet](docs/WAN.md) | Keys, port forwarding and a name for your server |
| [Automatic updates](docs/PS2SYNC.md) | ps2sync, starting it with the PS2, and copying covers to the drive |
| [Configuration](docs/CONFIG.md) | `nhddl.yaml`, server options, ports and Docker |
| [Building](docs/BUILDING.md) | What is in a release, building from source and the protocol |
| [NHDDL](nhddl/README.md) | The game menu: controls, devices, copying games and settings files |
| [udpfsd](udpfsd/README.md) | All options of the server |
| [Neutrino](neutrino/README.md) | The program that runs the games |

## Known limits

- **CHD:** the servers in a release can't read `.chd` files. Use [Docker](docs/CONFIG.md#docker), or [build the server](docs/BUILDING.md#server) with libchdr.
- **Wi-Fi bridges:** small ones, such as USB-powered Vonets, work in bridge mode. They can take 20 to 40 seconds to connect after power-on. ps2sync waits 15 seconds, so the first start may skip the update. Games with a lot of video may stutter on 2.4 GHz.
- **SSDs:** some don't work with the PS2 network adapter. The PS2 hangs when it starts and then shows the browser. Try another drive if that happens.
- **Long game options:** the PS2 passes at most 16 arguments and 256 bytes to a program. With many or long extra arguments in a game's options, the game can stop on a black screen. `nhddl/launch-args.txt` shows how much the last launch used.
- **PS1 games only:** NHDDL needs at least one PS2 game to open its list.

## Credits and licenses

This work builds on the following projects. Each directory keeps its original license.

- **udpfsd**: Ivan V ([pcm720](https://github.com/pcm720)), 2-clause BSD. See [`udpfsd/LICENSE`](udpfsd/LICENSE).
- **Neutrino** and the original UDPFS/UDPRDMA protocol and Python server: Maximus32 ([rickgaiser](https://github.com/rickgaiser)) and contributors, Academic Free License 3.0. See [`neutrino/LICENSE`](neutrino/LICENSE).
- **NHDDL**: [pcm720](https://github.com/pcm720), Academic Free License 3.0. See [`nhddl/LICENSE`](nhddl/LICENSE).
- **UDPFS Assault**: Copyright (c) 2026 Okeanos ([Okeanos86](https://github.com/Okeanos86/BDMAssault)), Academic Free License 2.0. The driver for PS1 games in `neutrino/iop/pops` is based on what it found out about POPStarter, and has parts of its code. See [`neutrino/iop/pops/LICENSE`](neutrino/iop/pops/LICENSE).
- **mmceman** (vendored in `nhddl/iop/mmceman`): MMCE Authors, MIT. See [`nhddl/iop/mmceman/LICENSE`](nhddl/iop/mmceman/LICENSE).
- [PSBBN Definitive Project](https://github.com/CosmicScale/PSBBN-Definitive-Project) and OSDMenu by their authors: the drive layout and boot menu ps2sync and `ps2hdd-boot.sh` are built around.

The v2 transport, WAN changes, ps2sync and scripts are by [ramseymcgrath](https://github.com/ramseymcgrath). They are released under the license of the directory they are in. Material in `scripts/` is released under the 2-clause BSD license.
