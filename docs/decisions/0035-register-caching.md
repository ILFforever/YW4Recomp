# 0035 — Guest registers in local variables: tried twice, parked

<!-- decision
state: rejected
date: 2026-10-28
replaces: none
code: recomp/function.py, recomp/regcheck.py
-->

Status: parked (owner, 2026-12-29), after a second try. The normal build doesn't use it; the code stays in
`recomp/function.py`, off unless `YW4_CACHE_REGISTERS` is set at translation (`1`: every function, `few`: only
where calls are rare).

**Why parked:** in every function it was slower and sometimes hung at start-up (2026-10-28). Where calls are rare it
is correct and doesn't hang, but the converted functions cost nearly the same as before (14.5% of busy CPU time
before, 14.1-14.3% after), and the frame rate runs are too noisy to prove a gain. The proof is in the last section.

**Take it up again if** a profile shows one long function with few calls taking a large share of the main thread,
or the generated code loses `restrict` on the CPUState pointer. Measure first with at least six pairs on an idle PC.

## Context

The skeleton functions `main+0xa77390` / `main+0xa79c00` (bone rotations to matrices, the hottest game code
on the main thread, about doubled at 21:9) are ~550 ARM instructions each and compile to ~12,800 x86 ones.
Every guest register lives in the CPUState, so nearly every translated instruction loads its registers from
memory and stores the result back, and the vector code moves lanes between vector and integer registers.
Other recompilers (N64Recomp) keep registers in locals so the host compiler can hold them in host registers.

## What was done

`cache_registers` rewrites a function's statements after emission: each register it mentions becomes a
local loaded at the entry; registers it assigns are written back to the CPUState before every call, tail
call, return and kernel call, and everything is reloaded after a call. A function with setjmp, or one that
hands the CPUState somewhere unknown, stays as it was. 40,227 of 40,228 functions in main took the new form.
All instruction checks and whole-function tests (`recomp.functest`, against the Pi) passed.

## Why it is off

- **Slower:** main thread 9.3–9.8 ms per frame against 7.97 ms (same benchmark as decision 0034). Most game
  functions call others often; the write-back and reload of every register around each call cost more than
  the locals save in the few math-heavy stretches. The code also grew (a full build took 616 s, not ~300).
- **Hangs at start-up** in 2 of 6 runs: the main thread waiting for a job, the workers waiting for work, two
  threads running with nothing advancing. Most likely a guest wait loop that reads a memory flag set by
  another thread: once the loop no longer touches the CPUState, the host compiler may read the flag once and
  loop on the old value (plain C loads may be moved out of a loop that writes nothing). Not proven.

## If it is tried again

1. A compiler barrier (`__asm__ volatile("" ::: "memory")`) at every backward jump, so a loop reads memory
   again each time round.
2. Use the calling convention: callees keep x19–x28 and the low halves of v8–v15, so those need neither the
   write-back nor the reload around a call; that roughly halves the per-call traffic.
3. Measure with the same benchmark before turning it on.

## Tried again, only where calls are rare (2026-12-29): still off

`YW4_CACHE_REGISTERS=few` (at translation) does it only in functions of 32 instructions or more with at most one
call per 64 instructions and no exclusive pair, with the compiler barrier of point 1 at every label a jump goes back to:
4,713 functions of main. A first version took only functions without any call (3,037, "leaf" below).

**It is correct as far as tested.** `python -m recomp.regcheck` (new, Windows) runs both forms of each of these functions
on the same random registers and memory: 3,171 of 4,704 ran to the end at least once and matched; the others always
stopped early on the random input, in both forms. main+0x129fc0 shows up as different: the compiler drops a load whose
result is not used, so only one form faults (they match at `--opt=-O0`). `recomp.functest` matches the Pi in every
mode, and none of the game runs hung.

**No gain shown.** Busy scene, no frame limit, one run of each build per round:

| Round | before | leaf | few |
|---|---|---|---|
| 1 | 96.1 fps | 104.1 | 102.6 |
| 2 | 120.0 | 105.3 | 103.5 |
| 3 | 101.5 | 102.4 | 101.7 |
| 4 | 100.4 | 104.5 | 102.9 |
| 5 | 101.0 | 105.3 | |
| 6 | 93.5 | 93.8 | |

(Later runs were spoiled by other work on the PC, up to 99% load: before 67.4 against leaf 49.7, then leaf 86.1 with no
partner.) "leaf" is ahead in five of six, by 0.3 to 8%, but the profiler
doesn't show where that would come from: the 4,713 functions took 14.5% of all busy time before, 14.3% with leaf and
14.1% with few (one recording each). main+0x1029e90 went from 1.59% to 1.18% with few; main+0x5f9e90, the hottest one
converted, did not get cheaper (1.68%, 1.70%, 1.86%). Probably because the CPUState pointer is `restrict`: between calls
the compiler may already keep guest registers in host registers, so locals add little.
