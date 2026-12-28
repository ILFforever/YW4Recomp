"""The game's own functions, registers in locals against registers in the CPUState (decision 0035).

    python -m recomp.regcheck              every function of main that changes, 60 random inputs each (Windows)
    python -m recomp.regcheck --cases 300

recomp.functest compares with real hardware, but its test code has no vector instructions. This compares the
two translations of the functions YW4_CACHE_REGISTERS=few changes: both run on the same random registers and
memory, and every register, flag and byte of memory must match afterwards. A call goes to a stand-in that
keeps a hash of every register it was given and leaves other values in them. An input that makes the function
fault (random data is not always a valid pointer) or loop too long must do so in both; those count as "stopped".
Generated code stays in a temporary folder.
"""

from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path

from tools.yw4 import config

from . import check, function, translate

PRELUDE = """#include "yw4rt.h"
extern int64_t fuel; extern uint64_t tail_to, seen; _Noreturn void bail(void);
void called(CPUState *c);
#undef YW4_TARGET
#define YW4_TARGET(t, c_) struct { void (*fn)(CPUState *); } cs_ = {called}, *c_ = &cs_; seen ^= (t);
#undef TAILCALL
#undef TAILCALL_INDIRECT
#define TAILCALL(f) do { tail_to = T_##f; return; } while (0)
#define TAILCALL_INDIRECT(t) do { tail_to = (t); return; } while (0)
#define FUEL if (--fuel < 0) bail();
"""

DRIVER = r"""
#include "yw4rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#define ARENA 0x20000
uint64_t yw4_image_base, yw4_sdk_base; int yw4_probe_any; int64_t fuel; uint64_t tail_to, seen;
static CONTEXT back;  /* where run() was before the function: every register, so nothing of ours is lost */
_Noreturn void bail(void) { RtlRestoreContext(&back, 0); __builtin_unreachable(); }
void yw4_probe(CPUState *c, uint64_t a) { (void)c; (void)a; }
_Noreturn void yw4_unimplemented(CPUState *c, uint64_t p, uint32_t e) { (void)c; (void)p; (void)e; bail(); }
_Noreturn void yw4_guest_trap(CPUState *c, uint64_t p, uint32_t e) { (void)c; (void)p; (void)e; bail(); }
static volatile int running;
static LONG CALLBACK fault(EXCEPTION_POINTERS *e) {
    if (!running) return EXCEPTION_CONTINUE_SEARCH;  /* our own bug: crash */
    *e->ContextRecord = back;
    return EXCEPTION_CONTINUE_EXECUTION;
}
typedef void Fn(CPUState *);
static uint64_t value(int pointers);
typedef struct { uint64_t off; Fn *a, *b; } Pair;
extern const Pair pairs[]; extern const int npairs;
static uint64_t seed, seed0;
static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed * 0x2545F4914F6CDD1Dull; }
static uint8_t *arena;
static uint32_t rfloat(void) { float f = (float)((double)(int64_t)(rnd() >> 40) / 65536.0 - 128.0); uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t value(int pointers) {
    uint64_t r = rnd();
    switch (r % 8) {
    case 0: return rnd() % 9;
    case 1: return rnd();
    case 2: case 3: return rfloat() | (uint64_t)rfloat() << 32;
    default: return pointers ? (uint64_t)(uintptr_t)arena + ARENA / 4 + (rnd() % (ARENA / 2) & ~15ull) : rfloat() | (uint64_t)rfloat() << 32;
    }
}
static __attribute__((noinline)) int run(Fn *f, CPUState *c) {
    fuel = 20000; tail_to = 0; seen = 0; seed0 = 12345; running = 0;
    RtlCaptureContext(&back);  /* a stop comes back here with running still 1 */
    if (running) { running = 0; return 0; }
    running = 1;
    f(c);
    running = 0;
    return 1;
}

void called(CPUState *c) {
    uint64_t w[sizeof *c / 8], h = seen; memcpy(w, c, sizeof w);
    for (size_t i = 0; i < sizeof w / 8; i++) h = (h ^ w[i]) * 0x100000001B3ull, h ^= h >> 29;
    seen = h;
    if ((fuel -= 200) < 0) bail();
    seed = seed0 += 0x9E3779B97F4A7C15ull;  /* the same values in both runs */
    for (int i = 0; i < 31; i++) if (i < 19 || i == 30) c->x[i] = value(1);  /* x19-x29 are the callee's to keep */
    for (int i = 0; i < 32; i++) { uint64_t keep = c->v[i].d[0]; c->v[i].d[0] = i >= 8 && i < 16 ? keep : value(0); c->v[i].d[1] = value(0); }
    c->nzcv = (value(0) & 15) << 28;
}
int main(int argc, char **argv) {
    int cases = atoi(argv[2]); (void)argc;
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint64_t size = strtoull(argv[3], 0, 0); DWORD old;
    uint8_t *img = VirtualAlloc(0, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (fread(img, 1, n, f) != (size_t)n) return 2;
    FILE *rf = fopen(argv[4], "rb"); uint64_t rel[2];  /* main's own pointers: offset, target offset */
    while (fread(rel, 16, 1, rf) == 1) { uint64_t v = rel[1] + (uint64_t)(uintptr_t)img; memcpy(img + rel[0], &v, 8); }
    VirtualProtect(img, size, PAGE_READONLY, &old);  /* a write to a global stops both */
    yw4_image_base = (uint64_t)(uintptr_t)img;
    /* nothing else within a 32-bit offset (scaled by 4) of it: a stray read faults, instead of finding our buffers,
     * which are not the same in both runs */
    uint8_t *room = VirtualAlloc(0, 1ull << 36, MEM_RESERVE, PAGE_NOACCESS);
    arena = VirtualAlloc(room + (1ull << 35), ARENA, MEM_COMMIT, PAGE_READWRITE);
    if (!arena) return 2;
    uint8_t *start = malloc(ARENA), *after = malloc(ARENA);
    AddVectoredExceptionHandler(1, fault);
    static CPUState s, a, b;
    long ran = 0, stopped = 0, bad = 0; int covered = 0, wrong = 0;
    for (int p = 0; p < npairs; p++) {
        int ok = 0, miss = 0;
        for (int k = 0; k < cases; k++) {
            seed = (pairs[p].off + 1) * 0x9E3779B97F4A7C15ull + k * 7919 + 1;
            for (int i = 0; i < ARENA; i += 8) { uint64_t v = value(1); memcpy(start + i, &v, 8); }
            memset(&s, 0, sizeof s);
            for (int i = 0; i < 31; i++) s.x[i] = i < 8 && rnd() % 4 ? (uint64_t)(uintptr_t)arena + ARENA / 4 + (rnd() % (ARENA / 2) & ~15ull) : value(1);
            for (int i = 0; i < 32; i++) s.v[i].d[0] = value(0), s.v[i].d[1] = value(0);
            s.sp = (uint64_t)(uintptr_t)arena + ARENA - 0x1000;
            a = b = s;
            memcpy(arena, start, ARENA); int ra = run(pairs[p].a, &a); uint64_t ta = tail_to, sa = seen; memcpy(after, arena, ARENA);
            memcpy(arena, start, ARENA); int rb = run(pairs[p].b, &b); uint64_t tb = tail_to;
            if (ra != rb || (ra && (ta != tb || sa != seen || memcmp(&a, &b, sizeof a) || memcmp(after, arena, ARENA)))) {
                if (!miss++) printf("main+%#llx: case %d differs (%s)\n", (unsigned long long)pairs[p].off, k,
                                    ra != rb ? "one of them stopped" : ta != tb ? "tail call" : sa != seen ? "a call's registers" : memcmp(&a, &b, sizeof a) ? "registers" : "memory");
                bad++;
            } else if (ra) ran++, ok = 1; else stopped++;
        }
        covered += ok; wrong += miss != 0;
    }
    printf("%d functions, %d ran to the end at least once; %ld inputs equal, %ld stopped in both, %ld differ (%d functions)\n",
           npairs, covered, ran, stopped, bad, wrong);
    return bad != 0;
}
"""


def both(code: function.Code, e: int, entries: set[int], prefix: str) -> str | None:
    """The function in both forms, renamed a_/b_, with a step counter at every label; None if it isn't changed."""
    fn = function.discover(code, e, entries)
    texts = []
    for mode in ("0", "few"):
        function.CACHE_REGISTERS = mode
        stats = function.EmitStats()
        src = function.emit_function(code, fn, entries, None, stats)
        if mode == "few" and not stats.cached:
            return None
        src = function.CALL.sub(lambda m: f"seen ^= 0x{m.group(1)[2:]}ull; called(ctx);", src)
        src = re.sub(r"^(L_\w+:)$", r"\1 FUEL", src, flags=re.M)
        texts.append(src.replace(f"void {function.fname(e, prefix)}(", f"void {'ab'[len(texts)]}_{e:x}(", 1))
    tails = {t for s in texts for t in re.findall(r"TAILCALL\((\w+)\)", s)}
    defs = [f"#ifndef T_{t}\n#define T_{t} 0x{t.split('_')[1]}ull\n#endif" for t in sorted(tails)]
    return "\n".join(defs + texts)


_work = None


def _init(*args) -> None:
    global _work
    _work = args


def _batch(batch: list[int]) -> list[tuple[int, str]]:
    code, entries, prefix = _work
    return [(e, s) for e in batch if (s := both(code, e, entries, prefix))]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cases", type=int, default=60)
    ap.add_argument("--opt", default="-O2", help="host compiler optimisation level")
    ap.add_argument("--only", metavar="OFFSETS", help="just these functions: 0x129fc0,0x57bb80")
    ap.add_argument("--jobs", type=int, default=8)
    args = ap.parse_args(argv)
    if sys.platform != "win32":
        sys.exit("recomp.regcheck: Windows only (it recovers from faults with a vectored handler)")
    cfg = config.load()
    modules = translate.load_modules(cfg)
    m = modules[0]
    entries = translate.entry_points(cfg, m)
    hooks, at_hooks = translate.load_hooks(modules)
    skip = set(hooks[m.name]) | set(at_hooks[m.name]) | set(translate.load_overrides(modules)[m.name])
    order = sorted({int(x, 16) for x in args.only.split(",")} if args.only else entries - skip)
    with ProcessPoolExecutor(args.jobs, initializer=_init, initargs=(m.code, entries, m.prefix)) as pool:
        found = [x for part in pool.map(_batch, [order[i:i + 256] for i in range(0, len(order), 256)]) for x in part]
    with tempfile.TemporaryDirectory(dir=cfg.work_dir) as tmp:
        t = Path(tmp)
        parts = [found[i::args.jobs * 4] for i in range(args.jobs * 4)]
        flags = ["-std=gnu11", args.opt, "-ffp-contract=off", "-w", *check.target_flags(), f"-I{check.INCLUDE}"]

        def build(i: int) -> Path:
            c = t / f"p{i}.c"
            table = "".join(f"    {{{e:#x}, a_{e:x}, b_{e:x}}},\n" for e, _ in parts[i])
            c.write_text(PRELUDE + "\n".join(s for _, s in parts[i])
                         + "\ntypedef struct { uint64_t off; void (*a)(CPUState *), (*b)(CPUState *); } Pair;\n"
                         + f"const Pair pairs[] = {{\n{table}}};\nconst int npairs = {len(parts[i])};\n")
            exe = t / f"p{i}.exe"
            r = subprocess.run([check.host_cc(), *flags, "-o", str(exe), str(c), str(t / "driver.c")],
                               capture_output=True, text=True)
            if r.returncode:
                raise RuntimeError(r.stderr[-3000:])
            return exe

        (t / "driver.c").write_text(DRIVER)
        relative, symbolic, _ = translate.resolve_relocations(modules)
        (t / "reloc.bin").write_bytes(b"".join(struct.pack("<QQ", o, v) for o, v in [
            *relative[0], *((o, v) for o, mod, v in symbolic[0] if mod == 0)]))

        def go(i: int) -> tuple[int, str]:
            r = subprocess.run([str(build(i)), str(cfg.work_dir / "exefs" / "main.bin"), str(args.cases),
                                str(m.mem_size), str(t / "reloc.bin")], capture_output=True, text=True, timeout=600)
            return r.returncode, r.stdout + r.stderr

        with ThreadPoolExecutor(args.jobs) as pool:
            results = list(pool.map(go, [i for i in range(len(parts)) if parts[i]]))
    for code, text in results:
        print(text.strip() or f"no output, exit code {code:#x}")
    failed = sum(code != 0 for code, _ in results)
    print("all match" if not failed else f"{failed} of {len(results)} parts failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
