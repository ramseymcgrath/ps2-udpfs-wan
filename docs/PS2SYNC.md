# ps2sync: update the PS2 from the server

ps2sync copies new versions of NHDDL, Neutrino and your covers from the server
to the PS2's internal hard drive. You don't have to take the drive out to update
it. You can start it by hand, or [at every power-on](#update-at-power-on).

It is optional. Without it, copy the `neutrino` folder to the PS2 again when
there is a new release.

## What you need

- A PS2 and server that already work, see the [quick start](QUICKSTART.md).
- An internal hard drive with the `neutrino` folder on its exFAT partition.
  ps2sync can't update a USB drive or memory card.
- A Linux computer that can reach your games folder. On Windows, use WSL. The
  scripts below need bash, GNU `find`, `sha256sum` and `python3`, which most Linux
  systems have. They are in the `scripts` folder of
  `ps2-udpfs-wan-<version>.zip`.

## 1. Put the files on the server

Make a folder named `NEUTRINO-V2` in your games folder. Copy everything from
`ps2/neutrino/` in the release into it:

```
games/
  NEUTRINO-V2/
    neutrino.elf
    nhddl-v2.elf
    ps2sync-boot.elf
    modules/
    config/
```

ps2sync only adds and replaces files. Anything else on the PS2 stays as it is, so
your `nhddl.yaml` is safe. If you put an `nhddl.yaml` in `NEUTRINO-V2`, it
replaces the one on every PS2 that syncs.

## 2. Make the file list

Run this from the unzipped release, after every change in `NEUTRINO-V2`:

```sh
bash scripts/mkmanifest.sh /path/to/games/NEUTRINO-V2
```

If your server uses keys, sign the list with the same keys file:

```sh
bash scripts/mkmanifest.sh /path/to/games/NEUTRINO-V2 --keys /path/to/keys.txt
```

Every PS2 checks that the files arrived complete. A PS2 with a key only accepts a
signed list.

### Keys

The script signs with the key from the `*` line. If your keys file has a line
per PS2, pick one with `--device <mac>`.

The list has one signature. All PS2s that sync from this server need the same
key, also when each has its own line in the keys file.

Keep the key private. Anyone who has it can sign updates for your PS2s.

## 3. Run it on the PS2

Copy `ps2/ps2sync.elf` from the release to the PS2 and start it from your
launcher, for example wLaunchELF. It reads the server's address and key from
`neutrino/nhddl.yaml`, then asks "Update the files on this PS2?":
- **Cross** updates the files.
- **Circle** only checks them.
- **Triangle** exits.

Without a controller in port 1, it only checks. At the end, it shows one of these:

| Message | Meaning |
|---|---|
| `Up to date` | Nothing to do |
| `Updated` | New files are in place |
| `Update available` | There are new files, but you only checked |
| `Update skipped`, `Update failed` or `Server can't be reached` | See [TROUBLESHOOTING.md](TROUBLESHOOTING.md#ps2sync) |

The old files are kept in `neutrino-bak/` on the drive, in a new numbered folder
for each update. ps2sync doesn't delete them.

## Cover art

NHDDL loads covers from the server's `ART` folder. ps2sync can copy them to the
hard drive, where NHDDL loads them faster. On the server:

```sh
python3 scripts/mkcovers.py /path/to/games
bash scripts/mkmanifest.sh /path/to/games/NEUTRINO-V2 --keys /path/to/keys.txt
```

The first command packs every `ART/*_COV.png` into `ART/covers.pak` and writes an
index to `NEUTRINO-V2/coverpack.idx`. Leave out `--keys` if you don't use keys.
On the PS2, the covers end up in `neutrino/covers.pak`.

- Run both commands again after you add covers. The PS2 then only copies the new
  ones.
- Covers have to be 8-bit RGB or RGBA PNG files up to 1 MB, without interlacing.
  The script lists the ones it skips. NHDDL still loads those from the server.
- Replaced and removed covers leave unused space in the file. Run `mkcovers.py`
  with `--rebuild` to free it. Every PS2 then copies all covers again.
- A copy that was cut off goes on where it stopped. If covers fail, the other
  files are still updated.
- Older versions copied each cover to `ART/` on the hard drive. NHDDL still
  looks there. You can delete those files once `covers.pak` is complete.

## Update at power-on

On a drive set up with PSBBN Definitive or OSDMenu, ps2sync can run each time the
PS2 starts and then open NHDDL. The steps below try it on a button first.

You need:
- a PS2 with a [key](WAN.md#1-keys) in its `nhddl.yaml`, and a signed list. This
  mode installs updates without asking, so it doesn't accept unsigned ones.
- the `neutrino` folder on the drive already, so NHDDL can start even if the
  first update can't run.
- a Linux computer with the PS2's drive connected, for example with a USB
  adapter, and
  [PSBBN-Definitive-Project](https://github.com/CosmicScale/PSBBN-Definitive-Project)
  in your home folder. The script uses `PFS Fuse.elf` from it. If it is somewhere
  else, set `PSBBN_DIR`.

1. Find the PS2's drive. Look at the size and model to be sure:

   ```sh
   lsblk -o NAME,SIZE,MODEL
   ```

2. Look at what the drive starts now. This doesn't change anything. Use your
   drive's name in place of `/dev/sdX`:

   ```sh
   sudo bash scripts/ps2hdd-boot.sh /dev/sdX inspect
   ```

3. Set it up for the R2 button. Without `--yes`, the script only shows what it
   would change:

   ```sh
   sudo bash scripts/ps2hdd-boot.sh /dev/sdX install --elf ps2/ps2sync.elf
   sudo bash scripts/ps2hdd-boot.sh /dev/sdX install --elf ps2/ps2sync.elf --yes
   ```

4. Put the drive back and start the PS2 with R2 held. If ps2sync runs and NHDDL
   opens after it, connect the drive again and make it automatic:

   ```sh
   sudo bash scripts/ps2hdd-boot.sh /dev/sdX install --button auto --elf ps2/ps2sync.elf --yes
   ```

Hold SELECT while the PS2 starts to skip the update. An update that the power
cut off is still finished.

When the network or the server is down, ps2sync waits up to 15 seconds for an
address from the router, then up to 15 seconds for the server (plus 3 for each
extra server in a list). It shows the result for 4 seconds and NHDDL starts with
the files on the drive.

**To undo it,** put the old `OSDMBR.CNF` back in `__sysconf/osdmenu/` on the drive
and delete `launcher/PS2SYNC.ELF` from `__system`. The script saves the old file
to `~/ps2-hdd-backup-<time>/` and prints these steps.

### What the script changes

It copies ps2sync to `hdd0:__system:pfs:launcher/PS2SYNC.ELF` and adds these lines
to `__sysconf/osdmenu/OSDMBR.CNF`:

```
boot_auto      = hdd0:__system:pfs:launcher/PS2SYNC.ELF
boot_auto_arg1 = -boot
boot_auto_arg2 = next=mass0:/neutrino/nhddl-v2.elf
```

Other entries stay as they are. The script refuses a drive that is mounted or
has no PS2 partition table, and reads its changes back at the end. `--next` picks
another program to open after ps2sync. The script only accepts programs on the
exFAT partition (`mass0:/...`), and you can repeat it for fallbacks.

Don't use `--next-arg` to give NHDDL an argument that starts with `-`, such as
`-mode=udpfs`. NHDDL then ignores `nhddl.yaml`, with the server and the key in it.

### Updating the boot program

NHDDL updates the ps2sync that runs at power-on (`launcher/PS2SYNC.ELF`). When a
sync brings a new `ps2sync-boot.elf`, NHDDL says "Update is available" the next
time it starts:
- **Cross** installs it and runs it once. It then opens NHDDL again.
- **Triangle** asks again at the next start.

NHDDL compares the new copy with the original before it uses it, and keeps the
old one as `launcher/PS2SYNC.BAK`. It only asks if it uses the internal hard
drive, which means that it starts from that drive or has `mode: ata` in
`nhddl.yaml`.

An NHDDL from before this feature doesn't ask. In that case, run the script
again. Until then, an old ps2sync can't read a list in `udpfs_server`, see
[WAN.md](WAN.md#a-ps2-that-boots-an-older-ps2sync).

## Reference

### How an update works

1. ps2sync gets the list, `MANIFEST.txt`. With a key it checks `MANIFEST.sig`, an
   HMAC-SHA-256 of the list. It also refuses a list with a lower serial number than
   the last one, so nobody can send an old signed set again. It keeps that
   number in `neutrino-bak/serial`. If the file is there but can't be read,
   nothing is updated and the log says `cannot read the last accepted serial`.
   Delete the file to accept the server's list again.
2. It downloads every new or changed file to `<name>.sync-tmp` and checks its
   SHA-256.
3. Only when all of them are good, it backs up the old files to
   `neutrino-bak/NNNN/` and puts the new ones in place. If that fails, it puts the
   old files back.
4. If the power goes out during step 3, the next start finishes it before it
   connects to the network. Every file that isn't the new one yet is replaced
   with its checked `.sync-tmp` copy. If a file can't be finished, the log says
   `RECOVER FAILED`, and ps2sync tries again at the next start.

ps2sync only writes to a drive that has a `neutrino/` folder. It uses the first
of `mass0:` to `mass3:` that has one. The list can have up to 128 files, with
paths under 160 characters.

Before an update, ps2sync also sets the PS2's clock from the server's if they are
more than 2 seconds apart. It doesn't do that when you only check.

### Arguments

For launchers that can pass arguments, and for the boot entry:

| Argument | Meaning |
|---|---|
| `-y` | Update without asking |
| `-n` | Only check |
| `server=<entry>[,<entry>...]` | Use these in place of the servers in `nhddl.yaml`: up to four addresses or names, each with an optional `:port` (default 62977) |
| `key=<hex>` | Use this in place of `udpfs_key` |
| `ip=<a.b.c.d>` | Static address. It can't reach a server outside its own network. The default is DHCP for up to 15 seconds, then 192.168.3.5 |
| `-boot` | Update without asking, then start the first `next=` program that exists. The update needs a key |
| `next=<path>` | Program to start after `-boot`, for example `next=mass0:/neutrino/nhddl-v2.elf`. Up to 3, tried in order |
| `--` | Everything after this goes to the `next=` program (up to 8 arguments) |

The log says `argument <n> ignored` with the reason when ps2sync can't use one,
for example a `next=` path over 90 characters or a fourth `next=`.

The [PS2's log](TROUBLESHOOTING.md#read-the-ps2s-log) has every step, and the
server that was used.
