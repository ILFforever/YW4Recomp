# Development tools

Tools for testing changes to the runtime and the renderer: running the game in a repeatable way, comparing
two settings, and timing shader builds. Paths come from `config.local.toml`; the game's environment variables
and keys are in [docs/debugging.md](../../docs/debugging.md). Nothing here contains game data.

| Tool | What it does |
|---|---|
| `python -m tools.dev.scene` | **Start here.** A test run by scene name, checked before and after: refuses what would fail silently, runs until the last scheduled frame, then says what was not done. One folder per task, one `result.json` per scene |
| `python -m tools.dev.run` | One run of the built game from a **fresh copy of a save**, with a replay and settings; prints the log's summaries |
| `python -m tools.dev.minimap` | Catches the minimap going blank: `run SCENE` or `play` (the owner walks around, their settings) with the runtime's minimap watch on, then a report of each short gap with the counts around it, the pictures and the draw lists |
| `python -m tools.dev.perf_compare` | Two settings, alternating runs of one replay; averages of game work, GPU time, CPU |
| `python -m tools.dev.shot_compare` | Side by side and difference of the same frames from two screenshot folders |
| `python -m tools.dev.frame_ab` | Compares two renderings **within one run** from image dumps of alternating frames |
| `python -m tools.dev.pipebench` | Builds `pipebench.c` and times **cold** Vulkan pipeline builds of translated shaders |
| `python -m tools.dev.spv_salt` | Makes a compiled shader new to the driver's cache, to test a cold start in the real game |
| `python -m tools.dev.settings_check` | Every setting changed in the running game and compared after a restart, every option of every row (~3 min, small windows, its own settings files). Run it after adding a setting or changing how they are saved (issue #50) |
| `python -m tools.dev.decisions` | Writes the decisions' index ([docs/decisions/README.md](../../docs/decisions/README.md)) from each record's header; `--check` also finds dead links, `decision NNNN` mentions of records that don't exist and code paths that are gone |
| `python -m tools.dev.bench` | Where the frame time goes, for every scene of the `bench` group (~2 h, nothing else open): GPU time per pass at the owner's settings and CPU time per thread uncapped at 1600×900, in `work/bench/` (JSON and CSV); writes the site's snapshot `docs/advanced/bench.js`. `--parse` rewrites the results from the last runs; scene names run only those |
| `python -m tools.yw4.flame` | A CPU **flame graph** of a run made with `YW4_PROFILE_STACKS=1`: every thread's time by call chain, or upside down (who calls the hot functions). The command to record one is at the top of `tools/yw4/flame.py`. Read it before rebuilding: the names come from the exe that made it |
| `python -m tools.dev.code_map` | Writes the site's code map data ([docs/advanced/](../../docs/advanced/)): every runtime module and function and who calls whom. Run it after runtime changes; `--check` exits 1 when it is out of date |
| `python -m tools.yw4.mainview` | Groups a traced frame into passes with the engine functions that draw them ([frame.md](../../docs/frame.md)) |

## A test run, start to finish

    python -m tools.dev.scene --list
    python -m tools.dev.scene lategame --task mytest --shots 1650 YW4_SET_AT=1600:YW4_ASPECT=21:9
    python -m tools.dev.scene busy-all --settings owner --task perf     # every busy scene, one table
    python -m tools.dev.scene --clean mytest

A scene is a save and a replay by name (`scenes.toml`). The runner exists because the same mistakes kept costing
an hour each; it checks them instead of a list of pitfalls having to be remembered:

- **Before:** the game isn't already running; the save and replay exist; `--settings` is `none`, `owner` (a *copy*
  of the owner's `settings.ini`, so a test can't change it) or a full path; every `ENV=value` name is one the
  runtime reads (`YW4_SHADOW=native` does nothing, silently: it is `YW4_SHADOWS`); 30 GB free before capturing.
- **How long:** until the last scheduled frame has been presented (`YW4_EXIT_AT`), not a guessed number of
  seconds, so 30 or 120 frames a second no longer matters. `--frames N` ends at a frame you choose.
- **After:** every scheduled frame was reached, every screenshot exists, the game didn't stop on an error, each
  same-frame A/B found 0 texels different. Exit code 1 and a `FAILED:` line otherwise.
- **Results as data:** `<work>/shots_<task>/<scene>/result.json` has the frame times in play (from 8 s after the
  3D world first draws), the spikes, and the run's events from the runtime's `perf_<time>.jsonl`
  (`runtime/src/events.h`: screenshots, setting changes, stalls with their cause, A/B counts, fatal stops). Read
  that; don't search the log's text.
- **One folder per task**, with the log, the perf files and the captures. `--clean TASK` deletes it;
  `--prune DAYS` deletes old files from `work/perf` and `work/logs`.

The game itself now says at a clean exit what it never got to (`yw4: never reached: YW4_SCREENSHOTS frame 900`),
also when started by hand. `tools.dev.run` is the plain launcher underneath, still there for owner play sessions.

## Local files these use (in `work/`, not committed)

- `work/inputs/*.txt`: input replays. `load_save.txt` presses through the title into whatever save is given;
  `walk.txt` walks through the town; your own recordings are `rec_<time>.txt` (every run records one).
- `work/testsaves/save_base_*`: saves to start from (copied to `save_run` before each run, because the game
  autosaves). The owner's: `save_base_walk` (town), `save_base_lategame` (bamboo forest, late game),
  `save_base_forest` (a forest cutscene), `save_school` (the schoolyard, daytime, a running NPC).
- A replay file can press keys: a line `k <tick> F1` at that replay tick (60 per second; key names are cut to 7
  letters, so `FULLSCR` toggles full screen as F11 does, while `F11` stays the draw trace of old recordings): F1 and `UP` `DOWN` `LEFT`
  `RIGHT` work the settings panel (recordings capture them), F10-F12 the capture tools, and F6 / F9 still switch the
  G-buffer / shadow pass (no longer keys in the window).

## Methods that worked

**Check mode before drawing.** Before a pass of ours draws anything, a check mode compares what it would use
with what the game binds, on every draw, and logs a summary (`YW4_SHADOWS=check`, `YW4_GBUFFER=check`). Then
the owner plays for a while in that mode: variety a scripted replay never has (moving NPCs, many areas). An hour
of play gave 4.9 million checked G-buffer draws (decision 0026).

**Replays repeat themselves.** While a replay plays, the game's main loop runs on a clock of exactly 1/60 s per
frame and the replay goes by frame (since 2026-10-31), so the same replay ends in the same place every run, however
slow a loading screen or shader build was (the town walk: 0.1% of pixels differ between runs, swaying trees).
The price: during the replay the game's time follows its frames, not the wall, so don't time things in a replay.
When the replay's last line has passed, real time again. Test runs also leave the mouse alone (`YW4_MOUSE=0`, set
by `tools.dev.run`), so the PC can be used meanwhile. A replay can be made longer by adding a line
`s <tick> 0 0 0 0 0` at the end.

**Compare within one run when it must be exact.** Across runs, things the replay doesn't drive (other threads'
timing, particles) still differ a little. To show that a change is exact, switch it on and off on alternating
frames of one run and dump the images:

    python -m tools.dev.run --save work/testsaves/save_school --seconds 150 \
        YW4_GBUFFER_ALTERNATE=1800 YW4_DUMP_IMAGE=7268f13000,7269783000 \
        YW4_DUMP_IMAGE_AT=1801,1802,1803,1804,1805,1806
    python -m tools.dev.frame_ab --addr 7269783000 --a 1801 1803 1805 --b 1802 1804 --noise 7268f13000

Things that move still differ between frames, so compare with an image the change does not touch (`--noise`):
the change is exact when its count is no larger. Drive such tests by frame number (an environment variable read
by the runtime), not by replay ticks: dumps are slow and the replay runs on in real time.

**Compare in the same frame when things move.** Alternating frames can't see a fault on a moving object (a
running character differs between frames anyway). `YW4_AB_AT=<frames>` runs the pass twice in those frames,
ours and the game's, from the same starting images, and compares every target texel by texel:

    python -m tools.dev.run --save work/testsaves/save_school --seconds 90 YW4_GBUFFER=native \
        YW4_AB_AT=1800,1850 YW4_AB_PASS=material

Each `yw4: ab:` line must say 0 texels differ. Check the tool before trusting a 0: `YW4_GBUFFER=check` (both
runs the game's) gives 0, and a deliberately wrong value (one matrix element x 1.0001) gives hundreds of
thousands. 24-bit depth is compared without its undefined top 8 bits.

**Time shader builds cold.** A shader change that is cheap at run time can still be slow to *compile*: the
driver compiles pipelines when a scene first draws them, so the game freezes on loading (the PCSS helper in all
~200 shadow shaders: up to 25 s per shader, decision 0025). `pipebench` builds a shader's pipeline with a random
string added so the driver's cache can't answer:

    python -m tools.dev.pipebench 06d03ad703b4bee5 56517c1a34837483

The game's own shaders take ~60-75 ms. For a real cold start in the game, salt the file with `spv_salt` and
look for `pipeline took` in the log (every build over 100 ms is logged).

**Find a value's source from the stack.** When the engine's data for a draw doesn't match a guess, search the
calling function's stack at the hook for a pointer whose memory holds the value the game bound: that found the
renderer's per-draw world matrix (`[sp+0x30]+0x40`, `runtime/src/gbuffer.c`) after the object's own matrix was
wrong for posed parts and moving objects.

## Pitfalls

- Close every `yw4.exe` before measuring or building: a second game spoils timings, and the build can't replace
  the exe while it runs (`run.py` refuses to start then).
- Writing C with a Python heredoc turns `"\n"` in C strings into a real line break and breaks the build: edit C
  files with an editor, or write the script to a file first.
- Find a run's log by the path `run.py` prints, never by "the newest file in `work/logs`": `ls -t` in Git Bash
  listed a 2026-10-23 log first on 2026-10-27, and a grep on it reported "no such line" for a line that was there.
  `dev_run_*.log` (what `run.py` captures) and `yw4_*.log` (the runtime's own copy, `runtime/src/log.c`) hold the
  same lines.
- `YW4_PCSS_DEBUG` changes nothing you can judge on screen: its value replaces the shadow mask's lookup, which the
  lighting then uses. Read it from the mask itself: `YW4_CAPTURE_FS=06d03ad7 YW4_DUMP_IMAGE_AT=<frame>`, decoded
  with `tools.yw4.capview.decode` (the mask is VkFormat 122, B10G11R11 float, not RGBA8: decoding it as bytes
  gives coloured bands); the value is in red. Mode 2 (radius) returns the game's own lookup (0 or 1, lit or not)
  where the search finds no caster, not a radius, so compare it against a capture with `YW4_PCSS=0`.
- A capture can be missing after a run (one of four on 2026-10-27, cause unknown): check the file exists before
  reading it.
- The owner can reach any place in the game faster than a replay can, and is a good judge of flicker: for
  visual checks, launch the game for them with the right settings and ask.
- `--shots`, `YW4_FLASH_SAVE` and `YW4_SET_AT` count **presented frames**, and `run.py` runs without a settings
  file, so at **30 frames/s**: 60 s of run reach about frame 1700, not 3600. A shot at a frame the run never
  reaches is silently not taken (2026-11-11: "screenshots broken" was only this). Give `--seconds` enough, or pass
  the owner's settings (`YW4_SETTINGS_FILE` with the FULL path to `work/build/settings.ini`: a bare `settings.ini`
  is looked for in the home folder, the repo root, and a new default one is made there).
- Replay keys `F1`, `F2`, `UP`, `DOWN`, `LEFT`, `RIGHT`, `ENTER` work the **old** panel, whatever LEGACY MENUS is.
  The in-game overlay has its own: `MENU` (Escape), `M_SET` / `M_CTRL` / `M_PERF` / `M_ARK` (its pages), `M_UP`, `M_DOWN`,
  `M_LEFT`, `M_RIGHT`, `M_OK`, `M_BACK`, `M_ALT` (on the Controls page: the keyboard view), `C_<x>_<y>` (a click, in units of 1600 x 900), and `KV_PEEK` (F2's
  quick look while playing) (`runtime/src/svc_hid.c`). `F12` in a replay takes a screenshot,
  overlay included (`YW4_SHOT_MENU=0` leaves it out). Example: settings page, Advanced, its last rows:
  `k 3300 M_SET`, six `M_DOWN`, `M_RIGHT`, twelve `M_DOWN`, then `F12` (run 240 s at 30 frames/s).
