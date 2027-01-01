# 0042 — Button icons that follow the device, and the mouse
<!-- decision
state: accepted
date: 2026-10-30
replaces: none
code: runtime/src/bindings.c, runtime/src/window.c
-->

Status: accepted, first version (2026-10-30). Icons checked in game for all four styles; the mouse camera and
switching devices while playing still need the owner's test.

## Context

The game's text and HUD show Switch buttons. On a PC the player uses a keyboard and mouse, or an Xbox,
PlayStation or Nintendo controller, and may rebind every input (CONTROLS page, F2). The icons should show what
the player actually presses.

The game still has the PC build's pieces: five icon sheets in `data/nx/font/font.cpk` (PlayStation, Xbox,
keyboard and mouse, the game's own, Switch), all loaded at start, and a camera path for mouse movement in the
field camera (`f_846260`) that the Switch build never feeds.

## Findings

- **Icons.** Text names an icon by a Switch tag, e.g. `[$gaiji_bt02_s000]`; command tags such as `<CMD_BACK>`
  become such tags through `menu_nx_gaiji_config.cfg.bin`. Each frame `f_a8c3f0(sheet, _, requests, count)`
  draws, for one sheet, the requests whose name it finds there, if the sheet's byte `+0x1c` is set; a request is
  0x38 bytes with the CRC-32 of the icon name at `+0`. The sheets are listed at `[main+0x58654f8]`.
- **Which btNN is which button.** The config file lists its 35 entries in Sony's pad bit order (select, L3, R3,
  start, up, right, down, left, L2, R2, L1, R1, triangle, circle, cross, square): bt09, bt11, bt12, bt10, the four
  D-pad icons, bt06, bt08, bt05, bt07, bt01..bt04. The game's text agrees (`bt05` + D-pad = the L shortcuts), and
  in game the PlayStation sheet's bt06/bt08/bt07 show L2/R2/R1 where the Switch shows ZL/ZR/R.
- **Variants.** `key_all_s100` / `s200` and `lst_`/`rst_` `s100`/`s200` are the left-right and up-down forms
  (text: "switch screens with L/R or `key_all_s100`"); the PlayStation and Xbox sheets name them `key_lr`,
  `key_updwn`, `l_lr`, `l_updwn`, `r_lr`, `r_updwn`. Their sticks are `gaiji_l` / `gaiji_r`, not `lst` / `rst`.
- **Mouse camera.** At `main+0x846bac` the camera reads a movement from `+0xcc`/`+0xd0` of its pad state; if it
  is nonzero and camera input is allowed (`+0x4ba`, `+0x4bb` both 0) it turns by it, scaled by the game's mouse
  camera speed (`main+0x56b9130`), instead of by the right stick.

## Decision

1. **Swap names, not pixels.** A hook on `f_a8c3f0`, before it runs for sheet 0, switches the PlayStation or
   Xbox sheet on and replaces each Switch button's CRC with the icon of what is bound to that Switch input now:
   the first bound key that has an icon, or the bound controller button by its position, in the connected
   controller's sheet (a Nintendo controller keeps the Switch sheet and its style suffix). The game's own name is
   remembered per request address, so a request swapped once can be swapped again when the device changes even if
   the game doesn't rewrite it. Groups (a whole stick, the whole D-pad) keep the Switch icon in keyboard mode: the
   keyboard sheet has no icon for a set of keys. The map's zoom is the exception (owner,
   2027-01-01): the wheel does it, so its hint shows the sheet's wheel with arrows and its slider's knob the wheel without. Keyboard icons for punctuation and numpad operators are left out
   until someone looks at the sheet (`gaiji_symbolNN` / `gaiji_num_euNN` are not named by key).
2. **Hooks inside a function.** The recompiler's hooks only ran at a function's start (0024). A `[[hook]]` with
   `at = "<offset>"` now runs the native function just before that instruction, also when a branch lands there;
   its result is ignored, and that function keeps its registers in the CPUState (no 0035 caching) so the hook sees
   them. The mouse hook writes the window's movement since the last frame there, every frame (nothing else clears
   it), and drops it while the game locks the camera.
3. **Mouse as input.** The window takes the mouse (relative mode) at start and on a click; Alt and the settings
   panel give it back. Clicks count only while the game has the mouse, and the click that gives it back is not a
   press. Mouse buttons and the wheel can be bound, but the defaults stay keys only (Enter and Escape stay A and B).
4. **Keyboard or mouse first (2026-11-13).** With keys and mouse, an input's icon is its first bound key, else its
   mouse button; in battles the mouse comes first (the owner attacks and aims with the mouse there, so the hint
   shows the mouse button, not the U and O keys bound to the same inputs).
5. **The PlayStation middle buttons (2026-11-13): two cells' pixels after all.** The game ships only a PS4 sheet;
   its select-position icon (bt09, the Switch's Minus, auto battle in battles) is the PS4 touchpad, the wrong
   button on every PlayStation pad: Create on a DualSense, Share on a DualShock 4, Select on a PS3 pad; and its
   start-position icon (bt10) says OPTIONS, which a PS3 pad calls Start. No icon in any sheet shows those, so
   swapping names can't help. `bindings_patch_sheet` rewrites the two cells in the game's memory: the pad's word
   over a pill in the style of the sheet's Options icon (the owner picked the look from mockups). Rows 0-23 are our
   drawing as BC7 blocks (`gaiji_create.h`, made by `python -m tools.yw4.gaiji_create`); rows 24-47 are the Options
   icon's own, read from the same texture, so no game pixels are in the repo. The sheet is found before its first
   upload (`gpu.c` `upload`) by a fingerprint of the touchpad cell's blocks; the hint hook rewrites the cells when
   the PlayStation model changes (SDL's pad type; `YW4_PS_MODEL` for tests) and calls `gpu_note_written`, after
   checking they still hold what it wrote. Our own screens follow the model too: the Controls page's names, and on a
   PS3 pad (no touchpad) the overlay opens with Select + Start. Nintendo pads use the Switch sheet, which is right.
6. **Xbox 360 pads (2026-11-13).** The Xbox sheet has View and Menu, right for Xbox One and Series pads; a 360
   pad's buttons there are Back and Start, marked with a left and a right triangle. For a pad SDL reports as a 360
   one, the middle 6 x 4 blocks of the two circle icons (x 12-35, y 16-31; the circle's edge stays the game's) get
   our triangles (`gaiji_create.h`), and the game's own middles, kept when the sheet is found (the View icon's
   fingerprint), go back for other pads. The Controls page then says Back / Start and the overlay hint shows the
   triangles. Known limit: many third-party pads (and Switch-style pads in X-input mode) report as a 360 pad and
   get the triangles too; `YW4_NINTENDO_LAYOUT` still gives the latter the Switch icons.
7. **The touchpad as a menu pointer (2026-11-14).** A DualSense sends finger positions over Bluetooth too (SDL
   switches it to its full reports; checked with `tools.dev.padtest`). While one of the game's menus (decision
   0057's mouse menus) or our overlay is open, the first finger moves the cursor like a laptop trackpad (from where
   it is; lift and drag again), and the touchpad click chooses: a click at the cursor in the overlay, the left
   button in a game menu. The owner's picks: trackpad, not the pad as the whole screen; click, not tap or Cross.
   The cursor really moves (`SDL_WarpMouseInWindow`), so both menu paths take it as the mouse with no new code;
   that motion still counts as the controller's, so the overlay's hints stay on the controller. Elsewhere the
   click still opens the overlay; in menus it opens and closes with Create + Options (Share + Options on a PS4
   pad), which the overlay's hint then names. `YW4_TOUCHPAD_SPEED` scales the movement (one stroke across the pad:
   55% of the window's width; 90% was too quick). While the touchpad moves it the cursor is a see-through grey disc
   with a white edge, like a console's pointer (the owner's pick from mockups), 3% of the window's height; the
   arrow comes back when the mouse moves.

## Rejected

- Copying keyboard pixels over the Switch sheet's cells at upload: works without knowing the draw code, but can't
  follow the bindings or switch between controller makers.
- Mapping mouse movement to the right stick: no game change needed, but a stick is a speed, so the camera would
  drift on after the mouse stops and feel floaty.
- Editing the generated C by hand (what the first draft of this did for the mouse hook): lost at the next
  `recomp.translate`.

## Change 2026-12-31: SOULTIMATE, a button of one's own

The game does the Soultimate on X and A pressed together in a fight. The Controls page gets a row for it, SOULTIMATE,
the first under KEYS FOR while it shows Battles (not there for Exploring, where it does nothing; owner, 2027-01-01): a key, a mouse button, a controller button, or two or three controller buttons held together.

- **What it does:** in a fight (`battle_stage` BATTLE_MAIN, or Blasters' missions, without the Stopwatching menu, the
  chat or the missions' R menu, whose A can retire) it presses X and A in the same reading. Nothing of the game's
  code is changed or hooked. The game has one command for this (`CMD_SUPECIAL_SKILL`): Great Change and Shadowside too.
- **In place of X + A,** on the device it is set on: there A isn't sent while X is held in a fight. A and X on their
  own are as always, and with nothing set (the default) nothing differs.
- **The combo's buttons** are the game's too. From the moment they are all down until each is let go they press
  nothing else; before that each does its own job, since waiting to see whether the others follow would delay it in
  every fight. A button with no job in battles (L) is the best one to start with.
- **Setting it:** the row waits until the first button is let go, so a combo is taken as it is held. Not the sticks'
  directions, nor Back, Start and the others the overlay uses. It is the battle set's
  (`BATTLE_PAD_SOULTIMATE=L SHOULDER + R SHOULDER` in the settings file); COPY THE EXPLORING KEYS leaves it alone.
- **The fight's prompt shows it too.** Beside the move's name the HUD has an X icon, a "+" and an A icon, one under the
  other (`docs/compare/img/61-ultrawide-battle.jpg`). The hint hook knows the pair by its
  place, an A icon right under an X icon, and shows the player's button there, on the device in use: two buttons in the
  two places; one in the middle, over the "+", with nothing in A's place; of three, the last two take turns in A's
  place, as there are only two icons to change.
- **Help and story texts too,** in battles or not. They hold the command's tag, `<CMD_SUPECIAL_SKILL>`, which the game
  turns into its two icons (`main+0x4e5830`) with system text 0xd1d5cd2d between: a "+", full width in Japanese. So an X
  icon with an A icon after it on the same line and room for that between, up to 1.7 icons: " or " would take 1.8, and
  the shortest hint of a bar ("Pin") with the spaces to the next one 2.1 (measured on
  `docs/compare/img/56-ultrawide-town-map.jpg`: an icon's box is as wide as its place in the line).
- **Cost:** the icon names are looked up by a table now, not one by one, so the hint hook takes less time than before with
  or without a button set (12 icons of a battle's HUD: 1.25 to 0.88 us, 1.02 with a combo). A reading of the buttons
  takes 0.015 us more. Whether it is a fight is only asked when the buttons are down.
- **With nothing set** the row shows the keys and buttons X and A are on ("Q + E", "Y + A"), not a dash: that is what
  does the Soultimate then. Clearing the row (Delete or X) brings it back (owner, 2027-01-01).
- Known limits: a paddle has no icon in any sheet, so with one X + A stays. The help's pictures (`help_img/hlp_*.g4tx`)
  are images: buttons drawn in them stay.

**The table by what the buttons do** (owner, 2027-01-01: "we already know" the names). A row reads "Yo-kai Beam", not ZR: the
F2 sheet's names (`kv_action`) for the set shown, with the direction where several rows do the same ("Move up"). A button
without a known action keeps its name, and the chosen row's text says what it does in cutscenes, then the Switch button in parentheses. The LIST SHOWS row
(`YW4_CONTROLS_ACTIONS`), at the bottom of the table, turns the button names back on. The older F1 menu keeps the button names.

Checked with `test_soultimate_button` and `test_soultimate_prompt` (tests/test_runtime.py): a made-up controller, keyboard
and HUD. In the game (Windows, an XInput controller, Y + B): moves on this command came out. The Soultimate itself, the
other devices, Blasters and what the prompt and the texts show were not looked at yet; that our icon is drawn over the
"+" is a guess.
