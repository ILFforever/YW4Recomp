# 0093 — Upscaled character textures: a tool that makes a mod

<!-- decision
state: accepted
date: 2026-12-29
replaces: none
code: tools/yw4/upscale.py
-->

Status: built 2026-12-29; the tool is kept, the mod is not used (Outcome). 507 of the 508 character models have a texture to upscale. Seen in the game: the ten in
the walk scene and those of the busy scene (with six other mods on); the rest are built the same way but not looked at.

## Outcome (2026-12-30): not used

The owner compared the same cutscene (Mystic Grove, 5120x2160) with and without the mod, thin ink lines (decision 0094)
in both, and saw no benefit. Enlarged 2.4 times, HD has crisper collar, sleeve and hat edges and thinner seams; at
normal size the two are hard to tell apart. Their mod folder (2.8 GB) is deleted; the tool stays and can make it again.

- **The art is flat colour**: an upscaler sharpens edges and fine texture, and there is little of either.
- **What looked low resolution was not the textures** but the ink lines and the game's FXAA, stepping in Switch pixels.
  Decision 0094 fixes that for everyone, without a mod.
- **The environment** (rock, ground, wood) was to be tried next; the owner finds the game's own good enough. Not tried.
- For next time: compare the original textures with every other fix on before upscaling anything.

## Decision

`tools/yw4/upscale.py` reads the characters' textures from the owner's own files, upscales them with Real-ESRGAN and
writes an ordinary mod folder (decision 0043). The runtime doesn't change. The mod holds game data: it stays on the
owner's machine (`work/`), never in the repository or a release. Real-ESRGAN (BSD-3) and texconv (MIT) are separate
programs the owner downloads; nothing of theirs is copied in here.

- **Colour textures** (name ends in a number) **and shading textures** (`_oc`). The first version left `_oc` out as
  data; but much of the drawing is there (nose, mouth, hair, folds), while a human's colour textures are mostly flat.
  Their channels are separate maps: each is upscaled as a grey picture. `_nml`, `_sp`, `_spm`, `_line` stay as they are.
- **x4, at most 2048 a side**: 1024 textures get x2. The mod is 2.8 GB (1.9 GB with colour alone).
- **Model `realesr-animevideov3`**: the bigger `realesrgan-x4plus-anime` took 4 times as long and put halos round
  dark lines.
- **Colours are pulled back to the source's**, exactly so where the source is flat (one step off, and BC1 rounded
  Summer's brown hair to a greener one), and nearly flat BC1 blocks are encoded by us: texconv rounds them to
  5-6-5, up to 4 of 255 off, and whole faces got greyer.
- The files are loose, so their entries in `cpk_list.cfg.bin` have the archive emptied (the game then reads the folder).

## The block height at 0x74

A texture's `NXTCH000` header holds the log2 of its block height at `0x74`, and the game reads the texels by it. It
depends on the height (128: 2, 256: 3, 512 and up: 4), so a resized texture needs a new value. The first full build
kept the old one: 384 textures were scrambled in the game while every check outside it passed, because our own reader
worked the value out from the size. 3 of 5,151 textures (132 and 36 high) store another value than the size gives,
so the tool now reads by the stored one.

## Known limits

- Thin soft lines can come out darker (the gold leaf pattern of `w00070000_20`).
- Humans gain little on screen. Organize Members at 5120x2160, pixels changed by more than 8 of 255 against the
  original: the boar Inosasaou 19.5% (4.4% with colour alone), Summer 4.3% (0.3%), whose face still looks soft. The
  cause was not the textures but two of the game's full-screen passes: decision 0094.
- Frame rate with colour alone, measured only on a Radeon 780M at 1080p: the walk scene held 30.0 frames/s with and without the mod.
