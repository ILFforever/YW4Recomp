# 0080 — Running modes: run without holding B (issue #18)

<!-- decision
state: accepted
date: 2026-11-18
replaces: none
code: runtime/src/run.c, runtime/src/run.h, recomp/overrides.toml, runtime/src/bindings.c, runtime/src/bindings.h, runtime/src/gamemenu.c, runtime/src/window.c
-->

Status: accepted (owner, 2026-11-17 and 18: the four modes, one Run key, the layout of the Controls page). Measured
with replays at 30 and 120 frames/s (Checks); the owner played it by hand.

## Context

Issue #18: running needs B held, which is uncomfortable while turning the camera; the reporter asked for a toggle.
On the Switch B does two things: a tap jumps, a hold runs. A run toggle has to leave the jump alone.

## How the game runs (traced 2026-11-17)

With `YW4_PROBE_DUMP` (walking against running in one replay), `YW4_WATCHW` write watches, and `llvm-nm` on
`yw4.exe` to name the recompiled function behind each host write address:

- Walking and running are the same action state (`action+0x8b5` = 7); running is a top speed, 6.55 against 9.0
  (`action+0xa4`, `+0xab0`), copied from `+0x6e0`, chosen in `main+0x1c2aa0` by `action+0x614 == 2`.
- That byte is a copy of `action+0x234`, set in `main+0x1bcd70` from the player's command object
  (`cmd = *(action+0x10f8)`): `+0x234 = cmd+0xa9 ? 2 : 1`.
- `cmd+0xa9` is set by the field's player controller, `main+0x1fe950` (one object, called once a frame), when its
  "run this frame" flag (`ctrl+0x5d`) is set. That happens when B's hold time (`ctrl+0x54`, + dt while B is down)
  is **greater than** a threshold from the game's config (`main+0x1531390`, 0.25 s), or, in the "moving" state only,
  while a carry-on timer (`ctrl+0x58`, - dt a frame) is above zero. `ctrl+0x5c` is "B was down last frame": when it
  is 0 the hold time starts again from 0. When B goes up, a long hold refills the carry-on timer (about 0.55 s); a
  short one is a tap, which jumps.
- B reaches the game as bit `0x4000` of the input object (`*(main+0x14d1008)`; held at `+0x8`), mapped from the
  Switch's bit 1 by the table at `main+0x12bdfb0`. The pad itself is read only in `main+0x964550`.

## Decision

1. **A hook before the player controller** (`yw4_hook_player_run`, `recomp/overrides.toml`): while running is
   wanted and the real B is up, it sets the controller up as if B had been held past the threshold: `ctrl+0x5c = 1`
   and `ctrl+0x54` a little over the threshold (the game's check is "greater than"). The controller runs by its own
   path, in any action state, and clears both values itself at the end of the frame.
2. **B stays the game's.** While the real B is down, and on the frame it goes up (when the game judges a tap by its
   hold time), the hook stays out, so a tap still jumps.
3. **Stopping is immediate:** when running is switched off, the carry-on timer the game set at the end of the last
   faked frame is cleared (else about 0.55 s more running). A real B hold still carries on as the game does.
4. **Four modes** (Controls page, RUNNING; `YW4_RUN_MODE`; a fifth below): DEFAULT (the game's; the Run key does nothing and is
   greyed out), ALWAYS (hold Run to walk), TOGGLE (Run switches running; off when a battle starts), HOLD (hold Run to
   run). Nothing changes in battles.
5. **One Run input of ours** (`INPUT_OURS`: read, never sent to the game): Left Shift; on a pad the left stick press,
   shared there with Close hints (no button is free), not marked as a clash. Close hints moved to Left Ctrl on the
   keyboard; a settings file from before (no `RUN` line) moves its Left Shift there when Left Ctrl is free.
6. **The Controls page:** RUNNING, then Run under it, below NINTENDO ICONS. Every row's help is now "what it is"
   above "how to change it" in a fixed-height area, so the table no longer resizes from row to row; a game input's
   "what it is" comes from the F2 sheet's action names (exploring, battles, cutscenes; the set shown first).

Why not the alternatives:

- **The carry-on timer alone** (tried first): the controller clears it outside the "moving" state, so a walk with
  turns fell back to walking; and it is cleared at the start of the frame unless the player ran the frame before.
- **Holding B for the player** (the input layer): the hold would also begin with a press, and a jump would need B
  let go and pressed again by us; the game's own run path is cleaner.
- **Patching the run speed**: running is more than a speed (animation, `cmd+0xa9` read elsewhere).

## Checks

Replay `work/inputs/run_modes.txt` on `save_base_walk` (schoolyard): three stretches of walking forward, the last with
a B tap. `YW4_RUN_KEY_TEST=<from>-<to>[,...]` holds the Run input (a replay feeds the Switch's buttons, not keys);
the player's speed from `YW4_PROBE_MEM` on `main+0x1bcd70`.

| Mode | Walk 1 | Walk 2 | Walk 3 + B tap |
|---|---|---|---|
| DEFAULT | 6.55 | 6.55 | 6.55, jump |
| ALWAYS, Run held in walk 2 | 9.0 | 6.55 | 9.0, jump |
| TOGGLE, pressed before walk 3 | 6.55 | 6.55 | 9.0, jump |
| HOLD, Run held in walk 3 | 6.55 | 6.55 | 9.0, jump |

- The same at 120 frames/s (`YW4_FPS=120`, `YW4_REPLAY_HZ=120`): every mode as above.
- TOGGLE on at frame 3905: running at 3906; off at 3960: walking at 3961 (was about 0.55 s).
- Left: while B is held for a tap (about 0.1 s) the player is at walking speed for those frames, then jumps and runs
  on. Covering it would mean faking B's hold during a real press, which is what broke the jump.

## Not done

- A pad button of its own for Run (none is free); the player can rebind it.
- An enemy-only target switch in battles (the game has allies only, Tab, and everyone, D-pad left / right): a
  separate feature, not started.

## Change 2026-12-08: a fifth mode, UNTIL STOP (owner)

Press Run while moving and you run until you let go of the left stick: the next push walks again, as in many
pad games. Run again also stops it, and so does a battle. A press while standing does nothing.

- The stick has to rest for 0.15 s before the run ends, so a flick to turn round doesn't drop it.
- "Moving" is the left stick past a quarter of its range **as the game gets it** (`svc_hid.c`), so the keyboard's
  movement keys and replays count too.
- A separate mode, not a change to TOGGLE: TOGGLE players keep what they have. Its value is 4, added at the end
  because the numbers are saved in settings.ini.

## Change 2026-12-28: B BUTTON, jump only (issue #34)

A player with Run on its own button asked for B to jump and nothing else: B held still ran in every mode, because
the hook stays out while the real B is down (point 2 above).

- **A setting, not automatic** (Controls page, B BUTTON, under Run; `YW4_B_JUMP_ONLY`): JUMP + RUN (as before, the
  default) or JUMP ONLY. New players start in HOLD, with Run on the left stick press on a pad: taking B's run away
  whenever Run has a button would take it from all of them. Greyed out in DEFAULT, where B is the only way to run.
- **How:** the game judges B by its hold time (`ctrl+0x54`) alone: above the threshold it runs (`main+0x201084`); let
  go at or below it, it jumps (`main+0x205594`). With JUMP ONLY the hook writes that time while B is down: just over the
  threshold while the mode wants running, else 0. On the frame B goes up it writes 0, so the press is a tap however
  long it was, and it jumps.
- **A jump out of a run:** the hold time being 0 on that frame, the jump's first frame would be at walking speed. The carry-on
  timer (`ctrl+0x58`) gets 0.1 s then, as the game's own has after a long hold.
- The jump still comes when B is let go, as in the game. Battles are untouched.

Checked with `work/inputs/run_b_jump.txt` on `save_base_walk`, speed and action state from `YW4_PROBE` on
`main+0x1bcd70` (B held 60 to 70 frames, over the threshold; Run by `YW4_RUN_KEY_TEST`):

| | B held while walking | B held while standing | B held while running |
|---|---|---|---|
| HOLD, JUMP + RUN | runs (9.0), no jump | no jump | runs, no jump |
| HOLD, JUMP ONLY | walks (6.55), jumps on release | jumps on release | runs on (9.0), jumps on release |
| ALWAYS, JUMP ONLY | (Run held: walks) jumps on release | jumps on release | runs on, jumps on release |

HOLD, JUMP ONLY gave the same at 120 frames/s. A short tap jumps in all of them. Not tried: the bike, a real
controller, TOGGLE and UNTIL STOP with JUMP ONLY (they reach the same code).

## Change 2027-01-01: a page of its own

The mode, Run and B BUTTON were three rows among the controller's settings, and the table read as a jumble (owner). They
are now on a Running page, opened from one Running row that shows the mode and what B does, as Mouse buttons is. The rows
keep their numbers in `bindings.c`; `rows_shown` says which are in the list. The older F1 menu has no pages and keeps all
three in its list.
