# PS1 games

NHDDL can start PS1 games from the server. They run in POPS, Sony's own PS1 emulator, which is started by POPStarter.

You have to get POPS, POPStarter and the games yourself. The network driver, `usbd.irx`, is in the release.

## What you need

- A server and NHDDL that already work with a PS2 game, see the [quick start](QUICKSTART.md). NHDDL only opens its list if there is at least one PS2 game.
- A server and `usbd.irx` from the same release. A newer server also works.
- A PS2 memory card in either slot, with 200 KB free. A PS1 card doesn't work. Set a PSxMemCard or similar to PS2 mode.

PS1 games only start from the server, not from the PS2's drive.

## Set it up

1. Make a `POPS` folder in your games folder on the server, with exactly these names:

   ```
   POPS/
     POPSTARTER.ELF
     POPS_IOX.PAK
     POPSTARTER/
       usbd.irx       from server/POPS/POPSTARTER/ in ps2-udpfs-wan-<version>.zip
       usbhdfsd.irx   usbd_bd_assault.irx, renamed
     <Game>.VCD       one file per game, with .VCD in upper case
   ```

2. Get `usbhdfsd.irx` from [UDPFS Assault](https://github.com/Okeanos86/BDMAssault/releases). POPStarter doesn't start without this file.
3. Start the server with the start script. It lets games write their saves to `POPS`. If you use your own command, add `POPS/*/*.VMC` to `-writable`:

   ```sh
   ./udpfsd -v2 -fsroot /path/to/games -writable 'VMC,nhddl,POPS/*/*.VMC'
   ```

## Play

Press Select in the title list until it shows "PS1" at the top, then pick a game and press Cross. This view is only there if the server has `POPS/POPSTARTER.ELF`.

- **First start:** POPStarter only loads its drivers from a memory card. NHDDL copies them to the first PS2 card if they are missing, and asks before it replaces different ones.
- **Leaving a game:** you go to the PS2's own menu or the card's launcher, not back to NHDDL.
- **RESET:** a tap turns the PS2 off, after a save that is being written. Tap it again to turn the PS2 on. This was only tested on a fat PS2. In PS2 games, RESET restarts the PS2 instead.

## Memory card

The drivers take up about 100 KB. A card with FreeMcBoot works, but the PS2 then starts from that card. Use one without it if the PS2 should start from its drive.

NHDDL writes the PS2's address, the server's address and your `udpfs_key` to `POPSTARTER/UDPFS.CFG` on the card when they change. Anyone who has the card can read the key.

## Saves

POPS writes `SLOT0.VMC` and `SLOT1.VMC` to `POPS/<Game>/` on the server. [The save sync](MEMORY-CARDS.md#saves-on-the-server-and-on-the-ps2s-drive) and `-vmc-history` don't cover these files, so back them up yourself.

If the server restarts, the game waits and goes on when the server is back.

## Cover art

Put covers in `ART/<Game>_COV.png`, named after the `.VCD` file. Square covers (140x140) keep their shape. The [cover file](PS2SYNC.md#cover-art) takes them too.

## Limits

- The driver uses the server NHDDL is connected to, with the same key. It loads each part of a game when POPS asks for it, so expect slow loading over the internet.
- The options of PS2 games, such as cheats, don't apply to PS1 games.
- PS1 games can't be copied to the hard drive.
- For a RetroGEM, NHDDL shows the game ID barcode while POPStarter loads. A few discs have no ID.
