# 0074 — Cheats: a page in the overlay, and unlimited Crank-a-kai

<!-- decision
state: accepted
date: 2026-11-15
replaces: none
code: runtime/src/cheats.c, runtime/src/cheats.h, runtime/src/crankprizes.c, runtime/src/romfs.c, runtime/src/settings.c, runtime/src/gamemenu.c, recomp/overrides.toml, launcher/ui/app.js, launcher/ui/index.html, launcher/src-tauri/src/ready.rs
-->

Status: accepted. The crank cheat was checked in the owner's play (late-game save, 2026-11-15): the count stayed at
30 while coins went down. The overlay page and the launcher switch build; not yet seen on screen or tried from the
launcher.

## Context

The owner wanted unlimited Crank-a-kai cranks per day, with each crank still costing a coin. The game allows 30 a
day on the owner's save (an older copy of it had 3). The prize table (`capsule_config.cfg.bin`) has no limit, and
the community mod that changes it only blanks prize conditions, so the limit had to be found in the running game.

## How the count was found

- Memory searches for 2-byte and 4-byte numbers going 30, 29, 28 found nothing that held: the count is **one
  byte**.
- The game autosaves after each crank. Copying the autosave after each one and comparing the copies showed one byte
  stepping down by one per crank (`AUTOSAVE/data.bin` offset `0x822`), with the day's limit (30) in the next byte.
- A byte-pattern search (`YW4_FINDBYTES`, `runtime/src/memscan.c`, a test tool) found the same bytes in memory, and
  a write watch on them caught one write per crank.

## The command that writes it

The write comes from `main+0x296560`, a script command (registered as `0xd0c06ed4` by the startup function at
`main+0xe7b0`) that the Crank-a-kai menu's script calls: "save one byte by ID". It looks the ID up in a sorted table
of (ID, slot) pairs and stores the value at `[save data + slot + 0x288]`. No game code calls it directly.

A hook just before its store (`main+0x2966a8`: x9 the ID, x20 the value) logged every change in a play session
(`YW4_TRACE_SAVEBYTE=1`). Only the Crank-a-kai's three IDs changed anything:

| ID | Slot | What |
|---|---|---|
| `a45a65ec` | 11 | Cranks left today: set to the limit at the day's reset, one down per crank |
| `9076e662` | 12 | The day's limit, set at the reset |
| `2f508d80` | 13 | A byte set at the reset (seen 8, 15, 3, 5) |

## The cheat

Unlimited Crank-a-kai (`YW4_CHEAT_CRANK`): when a store to `a45a65ec` would lower it, the hook puts the old value in
x20, so the count stays. The day's reset (a raise) still happens, and coins are spent as usual: they are an item
count elsewhere in the save. The hook reads the switch at every store, so it changes while the game runs.

Turned on with no cranks left (0, or 255, -1 as a byte), the count is set to 1 so the next crank can happen; it then
stays there (owner, 2026-11-15). The byte is found as the command finds it, through the ID table.

## Unlimited coins

Added 2026-11-17 for issue #17, where a player asked for coins that don't run out (`YW4_CHEAT_COINS`). Each crank
spends one coin through the game's "remove items" function (`main+0x4f2e90`: an inventory handle and how many). A
trace (`YW4_TRACE_ITEMREMOVE=1`) of the owner's play, cranking with a Crank-a-Coin, a One-Star Coin and an Old Coin,
showed one call per crank (count 1), all on the same path. At `main+0x4f3038` the item's ID is in w21 and the count
to take off is in w19. The store at `main+0x4f32c4` writes the count minus w19 (at least 0); a count left at 0
removes the item.

The cheat sets w19 to 0 there for the ten coins (the item config's `ITEM_CONSUME_INFO` entries in categories 107,
Crank-a-kai coins, and 111, Oni coins: Crank-a-Coin, One-Star, Five-Star, Special, Old, Y, Ark, Oni, Super Oni,
Ultra Oni). The count stays the same and the crank still counts as paid.

Not the script command the Crank-a-kai calls (`0x195e1fd9`, `main+0x293760`, "remove 1 of this item"): about 20
other scripts call it too (events, the battle item menu, the skill tree reset, equipment making), so the coins are
picked out by item ID instead. Spending a coin any other way, such as selling it, also keeps it while the cheat is
on.

Tested in the owner's play, 2026-11-17: with the cheat on, two cranks (Crank-a-Coin, One-Star) took 0 coins; after
it was turned off, the next crank took one. The switch is read at every call, so it changes while the game runs.

## Post-game prizes

Added 2026-12-30 (`YW4_CHEAT_PRIZES`): the Crank-a-kai gives the prizes it keeps for after the main story from the
start.

**What holds them back.** Each prize in `capsule_config.cfg.bin` is an entry `CPSL_PRIZE_TABLE_INFO_DATA`: prize id,
weight, two more values, and a condition (a string) or the int 0 for none. The conditions are expressions in base64.
In 129 of the 1,237 entries it is `GetGlobalBitFlag(0x2cb86a25) == 1`, a flag that chapter 10's script sets after the
final scenes. They are 8 Yo-kai (Arachnus, Azure Dragon, Insomni, Kyubi, Shirokuma, Tamamo, Toadal Dude, Venoct; 56
entries), souls (61) and 2 items (12), spread over the machines and coins.

**The cheat** (`runtime/src/crankprizes.c`) writes the int 0 over that condition and nothing else: 129 bytes of the
table change and its size stays. Prizes that wait for a chapter or a side quest keep their conditions. It is done as
the Diary's rows are (decision 0078): in memory at start, from the player's own copy, after the mods. So no game data
is in the repo, a mod's changes to the table are kept, and turning it off leaves nothing behind. A table with no such
condition, as a mod that unlocks everything makes, is left alone and the log says so.

More prizes in a machine means a smaller share for each of the others, as after the story.

**Launcher only.** The table is changed before the game runs, so a switch while playing would do nothing until the next
start. It is the first cheat in the launcher's "needs game restart" list; the game only carries its line over when it
rewrites settings.ini.

**Not setting the flag itself.** Going by the game's scripts and tables (not tried in play), the same flag also opens a
post-game map whose way back needs chapter 10 finished, and puts the final battle's rematch where the story's own
battle is. It decides shops, map items and battle drops too.

**Tested.**

- `RomfsTest.test_post_game_prizes`, on a made-up table: only that condition goes, a mod's copy keeps its other
  changes, and `YW4_CHEATS=0` or no such condition leaves everything as it was.
- `romfs_open` on the real 2.2.0 `gamedata.cpk` and `cpk_list`, alone and with the English patch and another mod: one
  list entry changes, and the table is byte for byte the one of a loose-file mod with the same edit.
- That mod was played on 2.5.0 (2026-12-29, chapter 2, Special Coins): 11 cranks gave Kyubi and Azure Dragon among
  others. Worked out from the save's random numbers, the same 11 give neither with the game's own table.

**Not tested:** this code in the running game, and the launcher's switch end to end (the page was only looked at in a
browser, where the switch sends the right key).

## Unlimited Arks

Owner, 2027-01-03: Arks that can be used again, as a cheat, so the limits of decision 0095 stay for everyone who doesn't ask.
One row with three choices (`YW4_CHEAT_ARKS`: 0, `daily`, `all`) and not two switches: one-time Arks without a limit but daily
ones with it is nothing anyone wants.

Ark Scan's page looks the tag's ID up in the save's list of used Arks (1,000 that work once, 300 of the day) and writes it
into the first free place, all in one function (`f_724ae0`). A hook between finding the Ark's row and that search
(`yw4_hook_ark_used`, `nfc.c`) gives the search an ID no list has, and the writing an empty one. So:

- Arks used before the cheat was on work again too, and the lists in the save stay as they were: with the cheat off, the
  game's limits hold again, also for those.
- The lists can't fill up.
- The item eleven Arks give the first time is still given once in a save: that is a list of its own.

The Ark Book shows none as used while it is on (`arks_unlimited`). Nothing online was changed: what was won this way can be traded.

## Where the switch is

The owner chose option B of the design canvas (<https://claude.ai/artifact/XcwzdE1gju4aNQJgxgE2e5>): a **Cheats**
page in the overlay's side menu, between Overlay and Report a bug, with the cheats as rows like the Settings page's.
The choice is saved in the settings file like any setting.

The launcher's Settings has a **Cheats** card of its own (under Playing) with a **Cheats page** switch (on by
default). Off, the game starts with `YW4_CHEATS=0`: the page is hidden, the keys pass over its place, and no cheat
acts whatever the settings file says.

The card's **Manage** button opens **Manage cheats** (owner, 2026-11-15): "Toggleable in game" lists the cheats the
game's page also switches, read from and written to the game's settings.ini (the same `YW4_CHEAT_CRANK` line, so the
last change wins; `ready.rs` `game_cheats` / `set_game_cheat`, which write only the known cheat lines); "Launcher
only (needs game restart)" is for cheats that can't change while playing (Post-game prizes). While any `yw4` runs, its
switches are locked (the game rewrites the file as it plays); the page looks every 2 s, so a game started from a
shortcut locks it too.

**The game says which cheats it has** (owner, 2027-01-03; game 2.7.0, launcher 1.9.0): the page used to be a fixed list in the
launcher, so a new cheat (Unlimited Arks) needed a new launcher, and a new launcher could show a switch an older game lacks.
Now it is built from `yw4 --cheats` (`cheats_print`), JSON: boxes with titles, in them each cheat's key, name, text and values. Two
values are a switch, up to four buttons, more a list; a number can be a slider. A box, a cheat and a choice can have a
picture, which comes in the list itself. The launcher writes only the lines and values named there. Made to last:
it passes over fields it doesn't know, shows a cheat of a kind it doesn't know with "update the launcher", and says so for the
whole page at another `format`. Games before 2.7.0 can't answer: they get the three cheats they have. An online list would need the
net and could still name a cheat the installed game doesn't have.

## Not done

- The launcher's switches have been seen (screenshots) but not used end to end: a launcher change picked up by the
  game, or the Cheats page switch off from the launcher.
- Report a bug moved one place down the side menu: a recording that reaches it with Down from Resume now lands on
  Cheats.
