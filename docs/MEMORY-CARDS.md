# Memory cards

Games can save to memory card images on the server instead of the card in the PS2. Each game gets its own 8 MB card.

Network games save to the real memory card in the PS2 until you set up a shared card.

Keep backups of your saves. The project is experimental.

## Set up cards on the server

1. Put a memory card image in the `VMC` folder of your games folder and name it `shared.bin`. New cards are copies of this one. It has to be an 8 MB image without ECC data (8,388,608 bytes), the kind OPL makes. PCSX2 card files are 8,650,752 bytes and don't work as they are.
2. Make a text file named `global.yaml` in the `nhddl` folder of your games folder, with this line:

   ```yaml
   mc0: /VMC/shared.bin
   ```

3. Start the server with `-vmc-template shared.bin`, so it can make the cards. Add `-vmc-history 10` to also keep older versions. [Server options](CONFIG.md#the-start-script) says where to put them.

When you start a game for the first time, the server copies `shared.bin` to the game's own card. Saves on the shared card come along. The game then uses the new card, for example `VMC/SLUS_212.69_0.bin`.

The server has to be able to write to `VMC`. The start script allows that.

## Choose a card for a game

Open the game's options with Triangle and pick "Memory card". Press Start to save the choice.

| Choice | Meaning |
|---|---|
| this game's own card | `VMC/<game ID>_0.bin`. This is the default. |
| the shared card | the card from `global.yaml` |
| off | the real memory card in the PS2 |

If a game's own card can't be opened, the game uses the shared card. `nhddl/launch-args.txt` in your games folder says which card the last launch used, and why.

If a game has its own `mc0` line in `nhddl/<game file name>.yaml`, that card is used.

### Make the cards yourself

You can also set up a whole library without `-vmc-template`. Turn the PS2 off and copy `shared.bin` to `VMC/<game ID>_0.bin` for each game. NHDDL shows the game ID under the cover.

## Undo a bad session

Run the server with `-vmc-history N` to keep the last N versions of each card. The server makes a copy each time a game opens a card that has changed since the last copy. The copies are in `.vmc-history/<card name>/` in your games folder, named after the date and time in UTC.

To go back, turn the PS2 off and copy a version over the card in `VMC`.

## Move single saves between cards

`scripts/vmctool.py` (Python 3, no packages needed) works on one save at a time. Turn the PS2 off before you change a card.

- `list <card>` shows the saves on a card with their size and date.
- `export <card> <save> [out.psu]` writes one save as a `.psu` file (the uLaunchELF format).
- `import <card> <file.psu>` adds a save to a card.
- `merge <from card> <to card> [save ...]` copies saves between cards, for example from a game's card back into the shared card.

`import` and `merge` refuse when the card is full or the save is already there, unless you pass `--replace`. They write a new image and rename it over the card. A failed run leaves the card as it was. They also refuse a card that has a newer copy in `.vmc-history` (the card is probably in use), unless you pass `--force`.

## Saves on the server and on the PS2's drive

You can copy a game to the PS2's drive with "Copy to this PS2" in its options and play it without the server. NHDDL keeps the memory card on the drive and the one on the server the same, so you can go on with the same save in both places.

This needs:

- a shared card in `global.yaml` that is in the `VMC` folder, as above
- the v2 server, with `VMC` writable (the start script does both)
- a drive in the PS2 that NHDDL uses: the internal hard drive, or without one the first USB, MX4SIO or iLink drive

When NHDDL starts, it compares the cards on both sides and copies the newer one over the other. It checks a game's card again right before you start the game.

- **What is copied:** the games' own cards that have saves on them. The server's cards go to the drive even if the game itself isn't there. Shared cards and the cards of PS1 games are not copied.
- **During a game:** only the card of the copy you started is written. Its saves reach the other side the next time NHDDL starts, not while you play.
- **Both have new saves:** NHDDL asks which ones to keep. Cross keeps the server's, Square keeps the ones on this PS2, and Triangle leaves both alone until the next start. The saves you don't keep go to `<card>.old` on the drive. NHDDL also asks this once for a game you played from both sides before you had this feature.
- **Cards without saves:** these never replace a card that has saves. A card counts as one without saves if it is formatted and empty, or still the same as the card the server makes new ones from, even when that card has saves.
- **Stopped copies:** a copy that fails or that you stop with Triangle leaves both cards as they were.
- **History:** with `-vmc-history`, the server also keeps the version it had.

Games on the drive use `VMC/<game ID>_0.bin` on the drive when that card exists.
