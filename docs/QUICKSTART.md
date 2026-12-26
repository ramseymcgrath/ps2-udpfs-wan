# Quick start

This guide gets a PS2 game running from your PC over your home network. It covers three things: a server program on the PC, one folder on the PS2, and the first launch.

The project is experimental. We have only tested it on a fat PS2 with the official network adapter and an internal hard drive. Slim PS2s, USB drives, memory cards and microSD memory cards should work but are untested.

## What you need

- A softmodded PS2 that can start an ELF file, for example with wLaunchELF or OSDMenu.
- A network port on the PS2: the network adapter on a fat PS2, or the built-in port on a slim with Ethernet.
- A network cable from the PS2 to your router. A Wi-Fi bridge also works, but a cable is easier for the first try.
- A PC or home server that stays on while you play. It needs Windows, macOS or Linux, and has to be on the same network as the PS2.
- Your own PS2 games as `.iso`, `.zso` or `.cso` files. `.chd` files need [a different build of the server](CONFIG.md#docker), and `.bin`/`.cue` files have to be converted to `.iso` first.

## 1. Download two zips

Get both from the [releases page](https://github.com/ramseymcgrath/ps2-udpfs-wan/releases):

- `ps2-udpfs-wan-<version>.zip` has the files for the PS2.
- `udpfsd-<system>-<version>.zip` is the server. Pick the one for your PC:

| Your PC | Zip |
|---|---|
| Windows, most PCs | `udpfsd-windows-amd64` |
| Windows on ARM | `udpfsd-windows-arm64` |
| Windows, 32-bit | `udpfsd-windows-x86` |
| Mac with an Apple chip (M1 or later) | `udpfsd-macos-arm64` |
| Mac with an Intel chip | `udpfsd-macos-amd64` |
| Linux, most PCs and servers | `udpfsd-linux-amd64` |
| Raspberry Pi with a 64-bit system | `udpfsd-linux-arm64` |
| Raspberry Pi with a 32-bit system | `udpfsd-linux-armv7` (`armv6` for the Pi 1 and Zero) |

Unzip both. On Windows, use "Extract All" and don't start anything from inside the zip.

## 2. Start the server

The start script makes a `games` folder next to it, with `DVD`, `CD`, `ART`, `VMC` and `nhddl` inside. If you already have a games folder for Open PS2 Loader (OPL), you can use that one. The script only adds the folders that are missing.

### Windows

1. Double-click `start-server.bat`. To use your own games folder, drag that folder onto `start-server.bat`.
2. If a blue window says that Windows protected your PC, click "More info" and then "Run anyway".
3. The Windows firewall asks about `udpfsd`. Allow it on **private networks**, or the PS2 can't find the server.

### macOS

1. Open Terminal, type `cd` and a space, drag the unzipped server folder into the window and press Return.
2. Start the server:

   ```sh
   sh start-server.sh
   ```

3. The first time, macOS blocks `udpfsd` because it is from an unidentified developer. Close the message, open System Settings, click "Privacy & Security", scroll down and click "Open Anyway".
4. Run `sh start-server.sh` again and click "Open". If macOS asks about incoming network connections, allow them.

### Linux

Open a terminal in the unzipped server folder and start the server:

```sh
sh start-server.sh
```

If the PC has a firewall, open UDP ports 62976 and 62977. With `ufw`, that is `sudo ufw allow 62976:62977/udp`.

To use your own games folder on macOS or Linux, put its path after the script: `sh start-server.sh /path/to/games`.

The server is ready when the last line has `v2 server listening` in it. Leave the window open while you play.

## 3. Add your games

Put DVD games in `games/DVD` and CD games in `games/CD`. You don't have to restart the server. The PS2 looks for new games each time you start NHDDL.

Start with one or two games to see that everything works.

## 4. Copy the files to the PS2

The PS2 needs the `neutrino` folder from `ps2-udpfs-wan-<version>.zip`. It is in `ps2`. It has NHDDL (the game menu) and Neutrino (which runs the games).

1. In the `neutrino` folder, rename `nhddl.yaml.example` to `nhddl.yaml`. You don't have to change anything in it for a home network.
2. Copy the whole `neutrino` folder to one of these places:

| Where | How |
|---|---|
| Internal hard drive | Copy it to the root of the drive's exFAT partition. PSBBN Definitive drives have one. This is the setup we tested. |
| USB drive | Copy it to the root of a FAT32 or exFAT drive. If your launcher doesn't show an exFAT drive, use FAT32. |
| Memory card | Copy it to a USB drive first, then use wLaunchELF to copy it to the root of the card. It needs about 1.5 MB of free space, or about 1.1 MB if you leave out `ps2sync-boot.elf`, which is only for hard drives. |
| microSD memory card (PSxMemCard, SD2PSX, MemCard PRO2) | Copy it to the root of the microSD card. Your launcher has to be able to open `mmce0:` or `mmce1:`. If it can't, use one of the other places. |

Keep the drive or card in the PS2 when you start a game.

### Without a hard drive

A slim, or a fat PS2 without a drive, uses the same files and the same `nhddl.yaml`. Games, saves on the server, cheats and PS1 games all come from the server, so they don't need a drive in the PS2. The differences are:

- **Offline copies** need a USB drive (FAT32 or exFAT). If NHDDL doesn't start from that drive, add `mode: usb` to `nhddl.yaml`. Games can't be copied to a microSD memory card.
- **ps2sync** only updates a hard drive. For a new release, copy the `neutrino` folder again.
- **Covers** load from the server's `ART` folder, one at a time.

## 5. Start a game

1. Connect the PS2 to your router and check that the server is running.
2. Open your launcher on the PS2 and start `nhddl-v2.elf` in the `neutrino` folder.
3. You should see a startup screen with "Loading your games" and changing messages under it. The PS2 is getting an address from your router and looking for the server. The first time, it also says "Failed to load title ID cache, all ISOs will be rescanned". That is normal, and a large library takes a while.
4. The list of games appears, with a light and "LAN server" at the top. The light is green when the connection is good.
5. Pick a game with up and down, and press Cross. The screen says "Launching" and the game starts.

Triangle opens a game's options. Start closes NHDDL. To leave a game, press RESET on the PS2.

Games save to the memory card in the PS2 until you [set up memory cards on the server](MEMORY-CARDS.md).

## If it doesn't work

NHDDL shows an error for about 10 seconds and then closes, so watch the bottom of the screen.

- **It waits for about a minute at "Initializing UDPFS backend", then says "No devices found" or "No targets found".** The server wasn't found:
  - Check that the server window is still open. It shows a `new session` line when a PS2 connects.
  - On Windows, open "Allow an app through Windows Firewall" and check `udpfsd` for private networks. Your network also has to be set to private in the Windows network settings.
  - Check that the PC and the PS2 are on the same router, and not on a guest network. Turn off any VPN on the PC.
  - If it still isn't found, add a line with your PC's address to `nhddl.yaml`, for example `udpfs_server: 192.168.1.10`.
- **It finds the server, then says "No targets found".** There are no games it can use. Check that they are in `DVD` or `CD` and are `.iso`, `.zso` or `.cso` files. The list needs at least one PS2 game to open, even if you only want to play PS1 games.
- **"Failed to initialize module ps2dev9" or "smap".** Turn the PS2 off and check that the network adapter is firmly attached.
- **"Couldn't find neutrino.elf".** Part of the folder is missing. Copy the whole `neutrino` folder again.
- **The list appears, but a game stays on a black screen.** Try another game. If that one works, try the first game's "Compatibility modes" in its options.
- **Videos in games stutter.** Use a cable instead of Wi-Fi for both the PS2 and the PC.
- **The server window closes or says it has stopped.** The reason is in the last lines. A line with `bind:` usually means that a server is already running.

[Troubleshooting](TROUBLESHOOTING.md) explains more messages and how to read the PS2's log.

## What to do next

- [Memory cards](MEMORY-CARDS.md): give each game its own card on the server, with older versions to go back to.
- [PS1 games](PS1.md): play them from the same server.
- [Cheats](CHEATS.md): add cheat codes and widescreen patches.
- [Automatic updates](PS2SYNC.md): let the PS2 update its own files from the server.
- [Playing over the internet](WAN.md): use your server away from home. Read this before you open a port on your router, because the server from this guide has no key and answers everyone who can reach it.
- [Configuration](CONFIG.md): all settings for NHDDL, and more options for the server.
