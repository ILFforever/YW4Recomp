# 0094 — Ink lines and the game's FXAA in real pixels

<!-- decision
state: accepted
date: 2026-12-29
replaces: none
code: runtime/src/gpu_draw.c, runtime/src/settings.c
-->

Status: built 2026-12-29, on by default. Two rows in the settings' developer options change it
live: INK LINES (`YW4_INK_LINES`) and GAME'S EDGE BLUR (`YW4_GAME_FXAA`). Compared at 5120x2160 with DLSS Quality.

## Context

Upscaled character textures (decision 0093) barely showed on screen. Capturing Summer's face after every pass
(`YW4_CAPTURE_FS`) showed a clean picture until two of the game's passes. Both keep their pixel step in cbuf 0 row 0
as 1/1600 and 1/900 (or 1/1920 and 1/1080). Resolution scaling (decision 0031) scales only the steps in cbuf 8 row 32.

- **Ink lines**: `ace8e4` finds edges in normals and depth, `4893be` shapes them, `89f685` multiplies them over the
  scene. At a high `YW4_RES` the lines are several pixels wide and soft, and cover ears, braids, mouth.
- **The game's own FXAA** (`2e3291`/`3f9fc9`): it blurs up to 4 of its pixels each way along an edge. That smeared
  the eyes and doubled the hair's edges, and then DLSS and the sharpening worked on the smear.

## Decision

The passes get a copy of the block with another step (`pixel_step_copy`), never longer than the game's:

- Lines: one real pixel (the owner's pick, 2026-12-29). They are paler than the game's and the finest break up (under
  the boar's chin, Summer's nose). MEDIUM is half-way between that and the game's: bolder, no breaks,
  a little less detail. OFF skips the three passes (only the blend, `89f685`, until
  2026-12-31): parts of faces go with the lines.
- FXAA: step 0 with TAA, FSR, DLSS or XeSS, which makes it a plain copy (our program then reads one texel, not nine):
  they smooth the edges themselves. Without
  them, one real pixel.

At the game's own resolution without those four nothing changes.
