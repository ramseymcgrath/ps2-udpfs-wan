# Cheats

NHDDL can turn on cheat codes and widescreen patches for PS2 games. The codes come from cheat files that you add yourself, in the `.cht` text format that OPL uses.

## Add a cheat file

Make a `CHEATS` folder in your games folder on the server and put one file per game in it, named `<game ID>.cht`, for example `SLUS_209.46.cht`. NHDDL shows the game ID under the cover.

If the PS2 has an internal hard drive that NHDDL uses, NHDDL looks in `CHEATS` on that drive first. For a game on a local drive, it looks on the game's own drive.

## Choose cheats

1. Select a game and press Triangle for its options.
2. Pick "Cheats" and press Cross. R1 also opens the list.
3. Turn codes on or off with Cross. Left and right move ten codes at a time.
4. Press Start to save the choice for this game, or Square to start the game without saving it.

The top of the list shows how many of Neutrino's 250 code lines are in use. A game can also use up to 5 hooks, which come from its mastercodes. NHDDL says "Too many codes" when a code doesn't fit. Mastercodes are marked "always on" and are used whenever any other code is on.

## Widescreen codes

Codes with "widescreen" in their name are on until you change the selection for that game. Turn them off in the list and press Start if a game has problems with them.

## Game versions

Some releases share a game ID, such as GTA San Andreas v1.03 and v3.00, but codes only work on the release they were made for.

If the first line of the cheat file names a version, like `(v1.03)`, and the game's file name has a different one, NHDDL doesn't list or use the cheats. If one of them has no version, NHDDL can't check this and uses the cheats anyway.

## If cheats do nothing

`nhddl/launch-args.txt` on the device the game is on says how many codes the last launch used, or why there were none. For network games, that is the `nhddl` folder in your games folder.

Cheats are also left out if you set `cfg` for a game yourself, for example with `cfg: udpfs-ra0`.

## File format

```
"Game title (USA) (v1.03) /ID SLUS_209.46"
Mastercode
90123456 0C012345
Widescreen
20123456 3F400000
```

A name followed by code lines is one cheat. A name without codes is a heading in the list. Lines that start with `//` are ignored.

## Make files for a whole library

`scripts/mkcheats.py` makes the files for all your games at once. It needs Python 3, the `CheatDatabase.txt` file from CheatDevicePS2, and `cache.bin`, which NHDDL writes to the `nhddl` folder when it lists your games. Codes from the database are matched by title and only for US releases, so check that they fit your version.

```sh
python3 scripts/mkcheats.py --cache /path/to/games/nhddl/cache.bin \
  --db CheatDatabase.txt --out /path/to/games/CHEATS
```

If you have an OPL widescreen pack, add `--widescreen` and the path of its folder of `.cht` files. Those are matched by game ID. The script replaces files with the same name in `CHEATS`.
