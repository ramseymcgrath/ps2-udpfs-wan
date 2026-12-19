# ps2sync: keep the PS2's files up to date from the server

ps2sync copies the server's `NEUTRINO-V2/` folder onto the PS2's internal
HDD exFAT partition (`mass0:/neutrino`). It reads the server address and key
from the drive's `neutrino/nhddl.yaml`, so a PS2 set up for NHDDL needs
nothing more. All its drivers are built in.

It only writes to a drive that already has a `neutrino/` folder. It uses the
first of `mass0:` to `mass3:` that has one, and does nothing when none does.

## On the server

1. Make a `NEUTRINO-V2/` folder at the root of the share, with the files the
   PS2 should have, laid out as in `mass0:/neutrino`: for example
   `neutrino.elf`, `nhddl-v2.elf`, `modules/`, `config/` and `nhddl.yaml`.
   The folder may hold only the files you want to push. Other files on the
   PS2 are left alone.
2. Sign it. Re-run after every change:
   ```sh
   scripts/mkmanifest.sh /path/to/games/NEUTRINO-V2 --keys /path/to/keys
   ```
   This writes `MANIFEST.txt` (sha256 of every file, plus a `# serial N` line),
   `MANIFEST.sha256` and `MANIFEST.sig`. The signature is HMAC-SHA-256 with the
   key from the keys file: the `*` line, or `--device <mac>`. The key is
   never printed. The script needs bash, GNU `find` and `sha256sum`, and
   `python3` for the signature (a Linux server has them).

A PS2 that has a key refuses:
- an unsigned or wrongly signed manifest
- a signed manifest without a `# serial` line
- a manifest with a lower serial than the last one it synced (so an old,
  validly signed set cannot be replayed)

Without a key, ps2sync only checks the files against the manifest's sha256.

Note: the manifest is signed with the same key the consoles hold. Anyone with
one console's key can sign updates for every console that shares it. Give
each console its own key (one line per MAC) if that matters to you.

## On the PS2

Run `ps2sync.elf` from any launcher. It shows what differs and asks:
X = sync, O = dry run, TRIANGLE = exit. With no controller in port 1, it
only does a dry run.

How an update is applied:
1. Every new or changed file is downloaded to `<name>.sync-tmp` and verified.
2. Only when all are good, each live file is backed up to
   `neutrino-bak/NNNN/` on the same drive and replaced. A journal records
   progress.
3. If anything fails, the swapped files are put back. A sync cut off
   mid-swap (power cut) is finished at the next start, before any network.

Before syncing, ps2sync sets the PS2's clock from the server's when they
differ by more than 2 seconds (a dry run leaves it alone). The server must
be recent enough to answer `/.udpfs-now`. With an older one the clock is
left as it is.

Arguments (from a launcher that passes them, or the boot entry below):

| Argument | Meaning |
|---|---|
| `-y` | sync without asking |
| `-n` | dry run |
| `server=entry[,entry...]` | Override `udpfs_servers` and `udpfs_server` in `nhddl.yaml`. Up to four IPv4 addresses or host names are tried in order, each with an optional `:port` (default 62977). |
| `key=<hex>` | Override `udpfs_key` in `nhddl.yaml`. |
| `ip=a.b.c.d` | static address (default DHCP, waiting up to 15 s, then 192.168.3.5 if no lease). A static address cannot reach a server outside its subnet |
| `-boot` | unattended: sync, then start the first `next=` that exists |
| `next=mass0:/path.elf` | program to start after `-boot` (up to 3, tried in order) |
| `--` | every argument after this goes to the `next=` program |

The first server that answers is used. ps2sync logs the selected entry and
why any attempted entries failed.

In boot mode, holding SELECT skips the sync. When the network or server is
down, the sync is skipped and the existing files boot after a short wait.
`-boot` requires a key.

## Automatic update at power-on (PSBBN Definitive / OSDMenu drives)

`scripts/ps2hdd-boot.sh` runs on a Linux machine with the PS2's HDD plugged
in (USB adapter). It needs
[PSBBN-Definitive-Project](https://github.com/CosmicScale/PSBBN-Definitive-Project)
for `PFS Fuse.elf`. Set `PSBBN_DIR` if it is not in your home directory.

From the unzipped release:

```sh
lsblk -o NAME,SIZE,MODEL                       # find the PS2 disk, e.g. /dev/sdX
sudo scripts/ps2hdd-boot.sh /dev/sdX inspect   # read only: shows the boot entries
sudo scripts/ps2hdd-boot.sh /dev/sdX install --button auto --elf ps2/ps2sync.elf        # shows the change
sudo scripts/ps2hdd-boot.sh /dev/sdX install --button auto --elf ps2/ps2sync.elf --yes  # writes it
```

In a repo checkout where ps2sync was built, `--elf` can be left out: the
default is `neutrino/ps2sync/ps2sync.elf`.

This copies ps2sync to `hdd0:__system:pfs:launcher/PS2SYNC.ELF` and sets
`__sysconf/osdmenu/OSDMBR.CNF`:

```
boot_auto      = hdd0:__system:pfs:launcher/PS2SYNC.ELF
boot_auto_arg1 = -boot
boot_auto_arg2 = next=mass0:/neutrino/nhddl-v2.elf
```

Without `--button`, it uses R2, so you can try it on a button first. `--next`
picks another program to start (a `mass0:/` path, repeat for fallbacks).
Other entries are kept. The script refuses a disk without a PS2 partition
table, or one that is mounted. It backs up the old `OSDMBR.CNF` to
`~/ps2-hdd-backup-<time>/`, and checks the result after remounting. To undo,
put that file back in `__sysconf/osdmenu/` and delete `launcher/PS2SYNC.ELF`.

Syncs never replace `launcher/PS2SYNC.ELF`. It stays the build you
installed until you run the script again. A build from before server lists
can't read a list in `udpfs_server`, so put the list in `udpfs_servers` and
keep `udpfs_server` a single entry (see [WAN.md](WAN.md)).

Before the first boot, copy `ps2/neutrino/` (with your `nhddl.yaml`) to the
drive's exFAT partition. That way `nhddl-v2.elf` is there even if the first
sync can't run.

Don't pass NHDDL `-mode=...` arguments with `--`: when NHDDL gets any `-`
argument, it ignores `nhddl.yaml`, including the server and key.
