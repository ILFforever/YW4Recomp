# 0091 — Copy the game's GPU data instead of sharing its memory

<!-- decision
state: plan
date: 2026-11-30
replaces: 0021 (part)
code: runtime/src/gpu.c, runtime/src/gpu_draw.c, runtime/src/gpu_query.c
-->

Status: built 2026-12-02 (steps 0-6). Since 2.4.0 the default no longer imports (owner 2026-12-02, before the #30 reporter tested it): `YW4_POOL_IMPORT=1` brings the import back. Agreed with the owner 2026-11-30. Steps 0-3 built. Step 0 is on by default since 2026-12-01 (it fixes
#31 and #36); the later switches are off. Step 3 costs +0.35 ms a frame on the GPU worker since 2026-12-01 (it was +0.7-1.5 ms;
see "Where it stands").

## TLDR

Today the GPU reads the game's vertex, index and constant data straight out of the game's own memory: decision 0021
shares (imports) all six memory pools, 1.4 GB, with Vulkan. That one choice is behind three open problems:

- **#30** (Linux, RX 9060 XT, kernel 7.3): 20 fps. The amdgpu kernel driver re-checks every shared page on every
  `vkQueueSubmit`: ~356,000 pages, ~11.6 ms a submit, 3 submits a frame. Proven with the reporter's kernel trace.
- **#31 / #36** (RX 9070 XT on Windows, RTX 5070 Ti): the minimap goes blank on the bike and bike speed lines stretch
  into streaks. The game's bytes are right when we translate the draw, yet the GPU draws something else. Likely the GPU
  reads the shared memory at a time or in a way that doesn't see the game's latest writes. Test build 2.3.900 checks
  this.
- **GPU speed on every PC**: everything not yet in video memory (constants, data the game rewrites every frame) is read
  across PCIe each frame. Decision 0028 cut busy-town GPU time ~3x by moving static geometry to video memory.

The plan: **copy what the GPU needs into buffers we own, and stop sharing the pools.** It is done in steps, each
behind a switch, each measured before the next.

## What the GPU reads from the pools today

Measured from the code (2026-11-30):

| What | Read how today | Changes |
|---|---|---|
| Static vertex/index data | copy in the 1 GiB video memory arena (0028), re-copied when its pages are written | rarely |
| Vertex/index data the game rewrites every frame (UI, minimap, effects) | **straight from the pool** (0028 gives up after 4 copies, `GEO_DYNAMIC`) | every frame |
| Constant buffers | **straight from the pool**, every draw | mostly every frame |
| Storage buffers (e.g. the brightness shaders' 4 bytes) | **straight from the pool**; the GPU may write them | per frame, by GPU |
| Occlusion results (`ReportCounter` SAMPLES_PASSED) | **written by the GPU into the pool** (`vkCmdCopyQueryPoolResults`, `gpu_query.c`) | per frame |
| Textures | already copied into images (staging + de-tiling) | no change needed |

So four kinds of data still touch the shared pools. All four must have another path before sharing can stop.

## Design

**1. A per-frame upload ring we own.** One large buffer (size from step 1's measurements; 64-256 MiB expected),
written by the CPU when a draw is translated, read by the GPU. Video memory the CPU can write (resizable BAR, `DEVICE_LOCAL
| HOST_VISIBLE`) where the driver offers enough of it, else plain `HOST_VISIBLE | HOST_COHERENT` system memory. Even the
system-memory case fixes #30: it is one ordinary allocation, not 1.4 GB of the game's pages.

The ring must know what the GPU still uses. Today's small rings (`ring_alloc` in `gpu_draw.c`) just wrap around and
trust they are big enough. The new ring records, per submission, how far it was filled. Before reusing space, it checks
that submission has finished, and waits if it hasn't (a log line when it ever has to, then the ring grows).

**2. Constant buffers: copied at every draw.** They are small, and nearly all change every frame. Copy
`min(bound size, 64 KiB)` into the ring and bind that. Step 0's switch already does this for small 2D draws.

**3. Vertex/index data the game rewrites: copied at every draw.** Only the bytes the draw uses: up to the last vertex
for plain draws, up to the highest index read for indexed draws (the index list is scanned at translation), plus the
instance range. Static data stays in the 0028 arena, which keeps its own change detection.

**4. GPU-written data gets a GPU-owned home.**
- Storage buffers: a video memory mirror per range, filled from the game's memory on first use and when the CPU
  writes its pages; GPU writes stay in the mirror and later GPU reads use it. If a measurement shows the CPU reads them
  back, add a read-back.
- Occlusion results: copied into a small read-back buffer of ours, then written into the game's memory by the CPU
  once that submission has finished (in `gpu_present`, or when the game waits on a fence). The game reads them a frame
  later at the earliest anyway (it can't know sooner on the Switch either); to be checked by comparing how many
  objects the occlusion test hides, before and after (`gpu_query.c`; `YW4_OCCLUSION=0` turns occlusion off).

**5. Stop sharing.** When nothing binds a pool buffer any more, the pools are no longer imported.
`YW4_POOL_IMPORT=1` keeps the old way for comparison and as a fallback for one release.

**Change detection doesn't get harder.** Dynamic data is copied on every use, so it can't be stale. Static data
already has detection (0028: Windows page write tracking; Linux: flushes, decision 0065).

## Steps

Each step is a commit (or a few) on master, behind a switch until its tests pass.

| Step | What | Done when |
|---|---|---|
| 0 | `YW4_DRAW_COPY`: small 2D draws read copies (7e33530). Debug build 2.3.900 for #31/#36 | **#36 confirmed fixed** (2026-11-30, RTX 5070 Ti: no blank minimap, no stretched speed lines at every spot it happened); **#31 confirmed fixed** (2026-11-30, RX 9070 XT). On by default since 2026-12-01 (`YW4_DRAW_COPY=0` turns it off) |
| 1 | **Measure.** `YW4_COPY_MEASURE=1`: per frame, the bytes every draw *would* copy, by kind (constants, dynamic vertices, indices, storage). Owner's bike ride, busy town (`save_base_lag`), a battle, a menu, a cutscene | **Done** (table below): affordable; ring 64 MiB |
| 2 | **The safe ring** (design 1), replacing the wrap-around rings for the copies | **Done** (55f071a): no waits at 64 MiB; at 1 MiB it waits and falls back without errors |
| 3 | **Constants copied for all draws** (design 2), switch `YW4_COPY_CONSTANTS` | **Built** (0bf72ea), picture equal; GPU worker +0.7-1.3 ms a frame in the busy town as first built, **+0.35 ms** after the changes of 2026-12-01 |
| 4 | **Dynamic vertices/indices copied for all draws** (design 3), switch `YW4_COPY_DYNAMIC` | **Built** (2026-12-02): +0.06 ms a frame on top of step 3; busy town 115-355 KiB in 10-80 ranges a frame |
| 5 | **GPU-written data** (design 4) | **Built** (2026-12-02), differently from the design: small imports (below). Occlusion counts equal to the imported run in 9 scenes |
| 6 | **Stop sharing** (design 5): test build for the #30 reporter first, then default on | **Built** (2026-12-02): `YW4_POOL_IMPORT=0`. **Not yet run on the #30 reporter's PC or any Linux amdgpu.** Their fps and the "gpu thread" line's `vkQueueSubmit` time decide the default |

**Step 1 measured** (2026-11-30, RTX 4070 laptop, `YW4_COPY_MEASURE=1`, steady windows of 600 frames):

| Scene | Draws | Constants (distinct) | Dynamic vertices | Dynamic indices | Largest frame | Already in video memory |
|---|---|---|---|---|---|---|
| Busy evening town (`save_base_lag`) | 1,930-1,960 | 4.2 MiB (1.8 MiB) | 0.2 MiB | 8 KiB | 5.7 MiB | 5.1 MiB |
| Owner's bike ride (`bike_owner.txt`) | 350-730 | 0.7-1.2 MiB (0.3-0.6) | 0.1-0.3 MiB | 15 KiB | 1.6 MiB | 1-2 MiB |
| Blasters save | 670 | 1.5 MiB (0.6 MiB) | 0.1 MiB | 4 KiB | 3.9 MiB | 4.1 MiB |
| Cutscene save | 920 | 1.8 MiB (0.7 MiB) | 0.1 MiB | 1 KiB | 2.0 MiB | 2.5 MiB |

- **Constants are almost all of it**, and many draws bind the same block in a frame: copying each distinct block once
  a frame (when the game hasn't rewritten it in between) roughly halves the bytes. At most ~2 MiB distinct a frame:
  a few tenths of a millisecond of `memcpy` on the worker. Affordable.
- **Ring size**: the largest frame was 5.7 MiB; three frames in flight plus headroom fit in **64 MiB**.
- **Storage buffers: 0 bytes** in all four scenes. Either these scenes bind none, or the game's few (the brightness
  shaders) aren't reached by the count; step 5 checks before relying on it.

Steps 3-6 also go ahead if 2.3.900 shows nothing, since #30 needs them anyway; only #31/#36
would then need another explanation.

## Where it stands (2026-11-30)

**Step 0 answered the main question for #31 and #36:** with small 2D draws reading copies taken at translation, the minimap
and the bike's speed lines are fine on both reporters' PCs (RTX 5070 Ti, RX 9070 XT). So the game's bytes change between our translation
and the GPU's read: the GPU read data the game had already rewritten. Copying is therefore a correctness fix, not only
a speed-up, and larger draws may be hit too, less visibly. Why the game rewrites them that early (its fence waits look
honest) is still open.


Step 3 measured in the busy town (`save_base_lag`, RTX 4070 laptop, GPU worker "command lists" per frame, three
600-frame windows):

| Run | 2400-3000 | 3000-3600 | 3600-4200 |
|---|---|---|---|
| Off | 5.9 ms | 6.9 ms | 6.7 ms |
| On, ring in video memory | 6.8 / 6.6 | 7.8 / 7.9 | 8.0 / 7.6 |
| On, ring in system memory (`YW4_COPY_RING_VIDEO=0`) | 7.5 | 8.9 | 8.6 |

- ~1.85 MiB copied and ~2.4 MiB reused a frame, no fallbacks. Picture the same as off (town walk, 3 frames: 0.01-0.02%
  of pixels differ, animation).
- The first version asked the driver how far the GPU was (`vkGetSemaphoreCounterValue`) at every copy: ~0.5 ms a
  frame. Now once a submission.
- The rest (+0.7-1.3 ms) is more than copying 1.85 MiB should take. Not measured: the suspect is the 16K-entry reuse
  table (640 KiB, ~6,000 lookups a frame, cache misses). Also not measured: the GPU time this saves.

**Timed by part** (2026-12-01, same scene and PC, 60 frames/s, a temporary patch that changed mode every 100 frames
within one run, 720 measured frames a mode; GPU worker ms a frame, frames 3500-7500):

| Mode | Command lists | Over off | Table search | Ring space | memcpy | GPU busy |
|---|---|---|---|---|---|---|
| Off | 8.18 | | | | | 5.88 |
| On, as built | 9.66 | +1.48 | 0.55 | 0.08 | 0.10 | 5.83 |
| On, search stops at a free slot | 9.52 | +1.34 | 0.18 | 0.07 | 0.19 | 5.89 |
| On, no reuse table (3.8 MiB copied) | 9.65 | +1.47 | 0.10 | 0.10 | 0.13 | 5.89 |
| Copies made, draws bind the game's memory | 9.81 | +1.63 | 0.18 | 0.19 | 0.10 | 6.10 |

- Two halves of the run differ by up to 0.4 ms for one mode, so the four "on" rows can't be told apart.
- **A bug in the search:** it walked all 32 slots on every miss (18 slots read a call). Fixed (it stops at the first
  free slot: 1 a call).
- **The three timed parts don't add up to the cost:** at most 0.73 of 1.48 ms, 0.4 of 1.34 ms after the fix. About
  1 ms is outside them.
- It is not the driver reading from the ring: binding the game's memory while still copying costs as much. Not
  tested yet: that the copying pushes other data out of the CPU's caches.
- **No GPU gain seen** in this scene on this PC (5.8-6.1 ms in every mode).

**Found and cut** (2026-12-01, later the same day; target: under 1 ms, then as low as possible). The part timers above
read too early: the CPU runs past a timer while a copy's memory traffic is still on its way. So each following run
switched one thing at a time and compared whole frames (busy town, RTX 4070 laptop, 60 frames/s, the mode changing
every 30 frames in one run, 840-1,100 frames a mode, trimmed mean of the GPU worker's command lists; repeated
checkpoints of a run agree within 0.03 ms, whole runs differ more, so compare within a column):

| Where the first +1.04 ms went (nine modes, each adding one step) | ms |
|---|---|
| Looking up the 16,384-slot table, and bookkeeping | 0.51 |
| Taking space in the ring | 0.12 |
| Reading the game's bytes | 0.28 |
| Writing them, and the GPU reading from the ring | ~0.13 |

| Candidate | Extra over off | Taken |
|---|---|---|
| The code before this (e9154b1) | +0.69 to +0.74 | |
| Table of 512 slots, one place per hash (99% of the reuse: 4,241 of 4,291 hits a frame) | 0.19 less | yes |
| The draw's blocks prefetched before its pipeline and vertex state are translated (first 1 KiB of each) | 0.11 less | yes |
| Prefetch of 256 bytes only | 0.06 worse than 1 KiB | no |
| Prefetch further ahead, by a second cursor over the command list (16 or 64 records) | 0.1-0.2 worse than per draw | no |
| Streaming (non-temporal) stores into the ring | 0.06 less | yes |
| Ring offsets without divisions | no gain | no |
| No reuse table at all; or one entry per stage and slot | 0.03 worse than 512 slots | no |
| Leaving out the log line's counting | no gain | kept |

**The result**, the changed code switched off and on within one run, 3,840 frames each:

| | Off | On | Difference |
|---|---|---|---|
| GPU worker, command lists | 6.97 ms | 7.32 ms | **+0.35 ms** |
| GPU busy | 6.45 ms | 6.35 ms | -0.10 ms |

Checked: the streaming copy on every size to 4 KiB and steps to 64 KiB at 16 source offsets (68,192 cases);
8.8 million copies in the game read back and equal to the game's bytes; screenshots off and on differ no more than two
runs with it off (0.11% and 0.27% of pixels, against 0.11% and 0.80%); other scenes and a ring in system memory ran
with no fallbacks; a 1 MiB ring waits and falls back as before. The recorded bike ride with it on: +0.0 to +0.2 ms,
the minimap as with it off (the pictures differ only in the moving characters and the frame counter).

- Not done, as it adds threads for a few tenths: copying on a thread of its own.
- Next: steps 4 and 6 for the #30 test build.

## What steps 4-6 became (2026-12-02)

The code showed the plan missed two readers and had one reader (storage buffers) better served another way.

- **Missing from the plan: two GPU reads of the pools.** The static geometry's copy into the video memory arena was a
  `vkCmdCopyBuffer` from the pool buffer, and the GPU texture de-tiling shader read its source straight from the pool.
  Both now go through a staging buffer the CPU fills (`YW4_COPY_GEOMETRY`, `YW4_COPY_DETILE`).
- **Storage buffers and occlusion counts: small imports, no mirror and no read-back.** Mirroring a storage buffer
  means copying it back for the game's CPU to read, at the right moment, and the game binds 4 bytes where its shaders
  use more. Instead `gpu_buffer_at` imports just the pages: 64 KiB around the request, with the same semantics as the
  pool import (the GPU writes the game's memory), a handful of pages for amdgpu to check. Measured in 9 scenes: 3-8
  imports, 40-488 KiB in all, the same all run. The storage buffers are three 4-byte ones near the end of a pool
  (the brightness shaders: `22d01556d2366ea7` frag; `1e0bf61b4e56fd83`, `ae88fe8213008954`, `085b92a1439f1a54` comp);
  the occlusion counts are a ring of 64 KiB blocks. Logged when made (`yw4: gpu: small import ...`) and the first 12
  storage buffer binds. At 1,024 imports it stops with a log line.
- **Staging memory is kept.** A staging block was made and freed for every submission; the CPU copies of geometry made
  that the loading hitch (a camera turn in the busy street: worst frame 49-77 ms, 22 spikes). Finished blocks of the
  default size are kept for the next uploads (32 at most, 128 MiB): worst frame back to 34 ms, as with the import.
  Geometry copies seen: 11-15 MiB in a frame, 1.2-2.7 ms.
- `gpu_pool_has` is the question "is this in a pool" for readers that read on the CPU; they no longer ask
  `gpu_buffer_at`, which would make an import.

**A cheap round on step 3** (2026-12-02, one run switching the old and the new code every 30 frames, 2,568 frames
each, a slow state of the machine: off 10.01 ms, before 10.44, after 10.34 ms, so +0.43 became +0.33): a block copied
earlier in the submission is found in the reuse table before the pools are asked about it, the pool that answered last is
remembered, the submission count is a variable and not a call, and the log's counting asks for the frame every 4,096
blocks, not every block. What is left, from the earlier timings: reading the game's bytes ~0.15 ms, the ring's space
~0.1, the table ~0.05, the write ~0.05. More would take a copy on a thread of its own or copying only what a shader
reads: not done, for a few tenths of a millisecond.

**Measured** (busy town, one run, off, constants copied, constants and vertices copied; the machine was in a slower
state than for the step 3 tables, so compare within the run): +0.43 and +0.49 ms a frame on the GPU worker, GPU time
-0.16 ms. So the whole chain costs ~0.5 ms a frame there, against ~0.35 for step 3.

**Checked with `YW4_POOL_IMPORT=0`, against the default** (2026-12-02, RTX 4070 laptop): the busy town, 8 more scenes,
the recorded bike ride and the camera-turn scenes ran without an error or a Vulkan message; the pictures differ no
more than two default runs of a scene do (0.04-1.2%; the diary scene, 4-12%, differs 4-10% between two default runs
too); the occlusion tallies are equal or off by 1-2 in 9 scenes; the minimap is right on the bike; frame spikes in the
busy-street camera turn are 10-18 in both modes over three runs each. **Not checked:** a battle (the replays reach
none), Linux, AMD, a card with little video memory, hours of play.

## Costs and risks

- **CPU time on the GPU worker.** Every copied byte is a `memcpy` on the thread that is already the slowest (0079).
  Step 0 measured ~30 KiB / ~50 draws a frame for 2D draws: nothing. A busy town's constants could be several MiB a
  frame: step 1 decides. If too much, copy only ranges written since the last frame (page tracking on Windows) and
  read the rest from a mirror.
- **Memory.** The ring (tens to a few hundred MiB) plus mirrors. The 1.4 GB import goes away, but that was the game's
  own memory, not extra.
- **Missing a reader.** Anything still binding a pool buffer after step 6 breaks. Before step 6: a check that logs any
  `gpu_buffer_at` call outside the allowed list, run over all test saves.
- **Testing needs repeatable runs.** The replay drift (a route recorded live goes off course on replay, 2026-11-30)
  isn't fixed yet. Until it is, A/B comparisons switch within one run (`YW4_SET_AT`), which doesn't need repeatability.

## Alternatives considered

- **One submit per frame** (instead of 3): cuts #30's cost ~3x, not to zero; does nothing for #31/#36 or GPU speed
  elsewhere, and adds a hang risk if any wait misses the batch. Could still be added later.
- **Share less** (import only the ranges the GPU reads): fewer pages per submit, but the game spreads data over its
  pools, so the gain is unknown; same reads over PCIe; #31/#36 unchanged.
- **Keep sharing, fix per driver**: 0086 (cached memory type) was that for #25/#31 and did not fix it.
