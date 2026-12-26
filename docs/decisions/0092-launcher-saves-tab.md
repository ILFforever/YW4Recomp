# 0092 — The launcher's Saves tab: import, export, no backups

<!-- decision
state: accepted
date: 2026-12-13
replaces: none
code: launcher/src-tauri/src/saves.rs, launcher/ui/app.js, launcher/ui/index.html, launcher/ui/style.css
-->

Status: built 2026-12-13, tested with `cargo test saves` and by hand on a copy of a test save (import from the
owner's Eden folder into an empty slot). Mockups: `work/mockups/launcher_saves/` (not in git).

## What it is

A **Saves** tab in the launcher (between Mods and DLC; the sidebar's Saves row opens it). It lists the five Diary
slots and the one Autosave (name, playtime, date, read from each slot's `HEADERSAVE`, layout in
`docs/research/diary-save-slots.md`). Per slot: **Export** (a zip) and
**Delete** (as the game's own: the Autosave stays). Header: **Import**, **Export all**.

Import has two steps. First the save: dropped on the popup or chosen (a zip made by the launcher, a save folder or
any folder above it, or a `data.bin` in it), or one click on an emulator save the launcher found (Eden, Yuzu, Citron,
Suyu, Sudachi, Ryujinx in their usual places). The launcher says where it is from (owner, 2026-12-26: no picking of a
platform): a PS4 save by its format, an emulator by its folder's name, a zip or our user folder as YW4 Recomp, anything
else as Switch (an emulator save copied elsewhere is the same files). Two buttons, file and folder, because Windows has
no picker for both. Then the slot to put it in, and two checkboxes, both off: **The Autosave**
and **System data**.

## Why the choices

1. **Autosave and System data are their own checkboxes.** Both files are shared by all five slots (decision 0078),
   and the Autosave belongs to one slot (`<user folder>.autosave-slot`, decision 0084). An import that wrote them
   without asking would replace another slot's progress or the player's settings. Ticking the Autosave makes the
   target slot its owner, so the game's Autosave row continues the imported game. Left unticked, the old Autosave keeps
   its slot and its row in that slot's `HEADERSAVE`, also when the import replaces that very slot's save.
2. **No backups.** The owner's call (2026-12-13). So the only safety is a confirm popup (red Replace button) before
   anything is replaced or deleted, plus Export.
3. **A failed import leaves the old save alone.** The files are copied into `<save root>/.yw4-import` first and
   checked for size; only then is each old folder moved aside and the new one renamed in (same volume). If that rename
   fails the old folder goes back. A crash in the last few renames is the one window left.
4. **The game must be closed.** It journals its saves (decision 0084) and would undo or overwrite our change; the
   Import button is off and a note shows while `yw4.exe` runs. Export still works.
5. **Any normal zip opens**, the launcher's own (stored) and compressed ones (Explorer's): people drop whatever they
   have (owner, 2026-12-26). Inflating uses `flate2` (MIT/Apache-2.0), already in the build through Tauri. Each file's
   size and CRC are checked; a zip with a password or another packing gets a message to unzip it and drop the folder.
6. **Checks before import:** `HEADERSAVE` must start with the Level-5 magic `ee ff f2 10` and be long enough for its
   two records, `USERDATA00` must not be empty. Names the game's slot pager prefixed (`1/5 Nate`) show without it.
7. **Layout of the files:** slot 1 is the user folder, slot *n* is `SLOTnn` inside it, as the runtime reads them. The
   launcher finds the user folder in a picked folder by looking up to seven levels down.

## PS4 saves

Import also takes a PS4 save and converts it. The format is the same on both consoles except for the record lists
of the first two sections of USERDATA00 and AUTOSAVE (the Switch has a 208-byte time-zone record, key `0x725ea090`,
the PS4 a 1-byte one); every later section is identical. So `saves.rs` (`ps4_to_switch`) takes a Switch-format save of
this game as a template, keeps its section 0 and 1 layout, fills each record from the PS4 file where key, length and
flags agree, and appends the PS4 file's other sections unchanged. A PS4 file is recognised by the short time-zone
record. The template is **the player's own save** (any slot or the Autosave), so no game layout is shipped; with none
yet, the import says to start a New Game once and save. Slot summaries (HEADERSAVE) are the same layout and are copied;
SYSTEM is the console's and is never taken from a PS4.

The idea comes from the notes in `bowtie/yw4-save-converter` (0 stars, no licence, so its code and its built-in template
data are not used, and the Import popup does not run or link it). Tested with synthetic files and with a real Switch
save converting to itself; **not tested with a real PS4 save**, which we don't have. A PS4 save from another game
version has a different tail length and is refused.

## Not known yet

- Whether the game accepts a save from an older game version. No version check exists; nothing in the files says
  which version wrote them. Measure with a real older save before adding a "wrong version" message.
- Ryujinx's save folders carry no title name, so they are found by their content (a valid `HEADERSAVE` and a
  `USERDATA00`), not by title id. Not tested against a real Ryujinx folder.
