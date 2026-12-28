/* Sampling profiler (Windows only).
 *
 * YW4_PROFILE=1 samples the thread that presents frames (the game's main thread);
 * YW4_PROFILE=submit samples every thread that submits GPU command lists instead.
 * YW4_PROFILE_FROM=<frame> starts at that frame, to skip start-up.
 * YW4_PROFILE_THREAD=<n> samples only guest thread n (the performance report's "thread n").
 * YW4_PROFILE=hitch samples the presenting thread but keeps only the samples of frames that took longer than
 * YW4_PROFILE_HITCH_MS (default 100): what the game did in a freeze, not on average (2026-11-11, the Demon Hand).
 * Hitch mode samples every guest thread (the presenting one may only be waiting for another): each key carries the
 * guest thread id in bits 48-62.
 *
 * Every millisecond a host thread stops each sampled thread, reads where it is, and lets it
 * go again. The counts go to work/perf/profile_<time>.txt (rewritten every 10 s and at exit)
 * as offsets into yw4.exe; a sample in a system DLL is unwound to its first yw4.exe caller
 * and marked with bit 63. `python -m tools.yw4.profile` names them with the executable's
 * symbol table. Only where a thread is, not who called it: time spent in a function itself.
 *
 * YW4_PROFILE_STACKS=1 (with any YW4_PROFILE mode) also records who called it: each sample's whole call chain goes
 * into a call tree, written to work/perf/stacks_<time>.txt; `python -m tools.yw4.flame` draws it as a flame graph.
 * The tree is one fixed table made at the start: nothing here may allocate or print while a thread is stopped, as
 * that thread may hold the heap's or the log's lock. */
#ifdef _WIN32
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602  /* GetCurrentThreadStackLimits */
#endif
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "kernel.h"
#include "nvn.h"

#ifdef _WIN32
#include <windows.h>

#define PROFILE_SLOTS (1 << 20)
#define MAX_TARGETS 48

static HANDLE targets[MAX_TARGETS];
static uint64_t target_tag[MAX_TARGETS];  /* hitch mode: the guest thread id << 48 */
static uint64_t cur_tag;
static volatile LONG ntargets;
static uint64_t *keys, *counts;  /* open addressing on the exe offset; key 0 = empty */
static uint64_t outside, total;
static uintptr_t exe_base, exe_end;
static volatile LONG stop;
static char out_path[128];
static int mode = -1;  /* 0 off, 1 presenting thread, 2 submitting threads, 3 presenting thread, hitches only */
extern uint64_t yw4_frames_presented;  /* dispatch.c */
static uint64_t pending[1 << 14];      /* hitch mode: this frame's samples, kept if the frame turns out long */
static int npending;
static uint64_t hitch_ms = 100;
static long readable_before;
static long long readable_ns_before;
static uint64_t from_frame;
static SRWLOCK lock = SRWLOCK_INIT;  /* the counts, between the sampler and write_out */

/* The call tree. A node is a function called from its parent node; its number is its place in the table, and the
 * roots' parent is the sampled thread (THREAD_NODE + index). `at` is the function's start: an exe offset, or a whole
 * address with bit 63 for a system DLL's. */
#define NODES (1 << 19)
#define THREAD_NODE 0x80000000u
#define MAX_FRAMES 192
#define AT_TAG (1ull << 61)  /* not a function: what the function above works on (yw4_profile_tag) */
#define AT_CUT (1ull << 62)  /* the chain could not be followed to its start (or was too long) */
typedef struct {
    uint64_t at;
    uint32_t parent, count;  /* count: samples that ended here */
    uint32_t used;
} Node;
static Node *nodes;
static uint32_t nnodes;
static uint64_t stacks_lost, stacks_cut;
static uint32_t pending_nodes[1 << 14];
static int npending_nodes;
static struct {
    uint64_t guest;       /* guest thread id, 0: one of ours */
    uintptr_t low, high;  /* its host stack */
    uint64_t tag, tag_fn;  /* yw4_profile_tag: the box, and the function (exe offset) it goes under */
} target_info[MAX_TARGETS];
static char stacks_path[128];
static int64_t stopped_ticks, stopped_max;  /* how long the samples held their threads */

static uint32_t child(uint32_t parent, uint64_t at) {
    uint64_t h = (at ^ (uint64_t)parent * 0xD6E8FEB86659FD93ull) * 0x9E3779B97F4A7C15ull;
    for (uint32_t i = (uint32_t)(h >> 45);; i = (i + 1) & (NODES - 1)) {
        Node *n = &nodes[i];
        if (n->used && n->at == at && n->parent == parent) return i;
        if (n->used) continue;
        if (nnodes >= NODES / 4 * 3) return UINT32_MAX;
        nnodes++;
        n->at = at, n->parent = parent, n->used = 1;
        return i;
    }
}

/* Follows the stopped thread's calls up from c, innermost first, and counts the chain in the tree. */
static void record_stack(LONG target, CONTEXT c) {
    uint64_t at[MAX_FRAMES];
    int n = 0, whole = 0;
    uintptr_t low = target_info[target].low, high = target_info[target].high;
    while (n < MAX_FRAMES - 1) {
        DWORD64 base;
        RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        uint64_t start = fn ? base + fn->BeginAddress : c.Rip;
        if (start - exe_base == target_info[target].tag_fn && n < MAX_FRAMES - 2) at[n++] = target_info[target].tag;
        at[n++] = start >= exe_base && start < exe_end ? start - exe_base : start | 1ull << 63;
        if (c.Rsp < low || c.Rsp + 8 > high) break;  /* not on its own stack: don't read there */
        if (fn) {
            void *data;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &data, &frame, NULL);
        } else if (n == 1) {  /* only the innermost function can be a leaf without unwind data */
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
        } else break;
        if (!c.Rip) {
            whole = 1;
            break;
        }
    }
    if (!whole) at[n++] = AT_CUT, stacks_cut++;
    uint32_t node = THREAD_NODE + (uint32_t)target;
    while (n--)
        if ((node = child(node, at[n])) == UINT32_MAX) {
            stacks_lost++;
            return;
        }
    if (mode != 3) nodes[node].count++;
    else if (npending_nodes < (int)(sizeof pending_nodes / sizeof *pending_nodes)) pending_nodes[npending_nodes++] = node;
    else stacks_lost++;
}

/* The tree as text: "thread", "module" (where each DLL was loaded) and "node" lines. Lock held. */
static void write_stacks(void) {
    FILE *f = fopen(stacks_path, "w");
    if (!f) return;
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    fprintf(f, "# samples %" PRIu64 " cut %" PRIu64 " lost %" PRIu64 " stopped_us_avg %.2f stopped_us_max %.1f\n", total,
            stacks_cut, stacks_lost, total ? 1e6 * (double)stopped_ticks / (double)hz.QuadPart / (double)total : 0.0,
            1e6 * (double)stopped_max / (double)hz.QuadPart);
    for (LONG i = 0; i < ntargets; i++) fprintf(f, "thread %x %" PRIu64 "\n", THREAD_NODE + (uint32_t)i, target_info[i].guest);
    HMODULE seen[256];
    int nseen = 0;
    for (uint32_t i = 0; i < NODES; i++) {
        if (!nodes[i].used) continue;
        fprintf(f, "node %x %x %" PRIx64 " %u\n", i, nodes[i].parent, nodes[i].at, nodes[i].count);
        if (!(nodes[i].at >> 63)) continue;
        HMODULE m;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)(uintptr_t)(nodes[i].at & ~(1ull << 63)), &m))
            continue;
        int k = 0;
        while (k < nseen && seen[k] != m) k++;
        if (k < nseen || nseen == 256) continue;
        seen[nseen++] = m;
        char path[MAX_PATH] = "";
        GetModuleFileNameA(m, path, sizeof path);
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((uint8_t *)m + ((IMAGE_DOS_HEADER *)m)->e_lfanew);
        fprintf(f, "module %" PRIxPTR " %x %s\n", (uintptr_t)m, (unsigned)nt->OptionalHeader.SizeOfImage, path);
    }
    fclose(f);
}

static void add(uint64_t key) {
    for (uint64_t i = (key * 0x9E3779B97F4A7C15ull) >> 44;; i = (i + 1) & (PROFILE_SLOTS - 1)) {
        if (keys[i] == key) {
            counts[i]++;
            return;
        }
        if (!keys[i]) {
            keys[i] = key, counts[i] = 1;
            return;
        }
    }
}

static void write_out(void) {
    AcquireSRWLockExclusive(&lock);
    FILE *f = fopen(out_path, "w");
    if (f) {
        fprintf(f, "# samples %" PRIu64 " outside %" PRIu64 "\n", total, outside);
        for (size_t i = 0; i < PROFILE_SLOTS; i++)
            if (keys[i]) fprintf(f, "%" PRIx64 " %" PRIu64 "\n", keys[i], counts[i]);
        fclose(f);
    }
    if (nodes) write_stacks();
    ReleaseSRWLockExclusive(&lock);
}

static void record(uint64_t key) {
    if (mode != 3) add(key);
    else if (npending < (int)(sizeof pending / sizeof *pending)) pending[npending++] = key | cur_tag;
}

/* Hitch mode: at each new frame, the last frame's samples go to the counts if it was long, else away. */
static void frame_check(void) {
    static uint64_t last_frame, last_ms;
    uint64_t f = __atomic_load_n(&yw4_frames_presented, __ATOMIC_RELAXED), now = GetTickCount64();
    if (f == last_frame) return;
    if (last_ms && now - last_ms >= hitch_ms && npending && last_frame >= from_frame) {
        for (int i = 0; i < npending; i++) add(pending[i]);
        for (int i = 0; i < npending_nodes; i++) nodes[pending_nodes[i]].count++;
        fprintf(stderr, "yw4: profile: frame %" PRIu64 " took %" PRIu64 " ms: its %d samples kept\n", last_frame,
                now - last_ms, npending);
        /* host.c counts host_readable's calls and callers: a long frame's system calls, named (2026-11-12) */
        extern volatile long host_readable_calls, host_readable_caller_n[8];
        extern volatile uintptr_t host_readable_callers[8];
        fprintf(stderr, "yw4: profile:   host_readable calls in it: %ld; callers so far:", host_readable_calls - readable_before);
        for (int i = 0; i < 8; i++)
            if (host_readable_callers[i])
                fprintf(stderr, " exe+%#llx x%ld", (unsigned long long)(host_readable_callers[i] - exe_base),
                        host_readable_caller_n[i]);
        extern volatile long long host_readable_ns, host_readable_max_ns;
        fprintf(stderr, "\nyw4: profile:   host_readable time in it: %lld ms, longest call %lld ms\n",
                (host_readable_ns - readable_ns_before) / 1000000, host_readable_max_ns / 1000000);
        host_readable_max_ns = 0;
    }
    {
        extern volatile long host_readable_calls;
        extern volatile long long host_readable_ns;
        readable_before = host_readable_calls, readable_ns_before = host_readable_ns;
    }
    npending = npending_nodes = 0, last_frame = f, last_ms = now;
}

static void sample(LONG target) {
    HANDLE t = targets[target];
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    if (SuspendThread(t) == (DWORD)-1) return;
    CONTEXT c = {.ContextFlags = CONTEXT_FULL};
    if (GetThreadContext(t, &c)) {
        total++;
        if (nodes) record_stack(target, c);
        if (c.Rip >= exe_base && c.Rip < exe_end) {
            record(c.Rip - exe_base);
        } else {
            /* In a system DLL: unwind to the first yw4.exe frame, the caller (bit 63 marks it). */
            outside++;
            for (int depth = 0; depth < 64 && c.Rip; depth++) {
                DWORD64 base;
                RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry(c.Rip, &base, NULL);
                if (fn) {
                    void *data;
                    DWORD64 frame;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &data, &frame, NULL);
                } else {  /* a leaf: the return address is on top of the stack */
                    c.Rip = *(DWORD64 *)c.Rsp;
                    c.Rsp += 8;
                }
                if (c.Rip >= exe_base && c.Rip < exe_end) {
                    record((c.Rip - exe_base) | 1ull << 63);
                    break;
                }
            }
        }
    }
    ResumeThread(t);
    QueryPerformanceCounter(&t1);
    stopped_ticks += t1.QuadPart - t0.QuadPart;
    if (t1.QuadPart - t0.QuadPart > stopped_max) stopped_max = t1.QuadPart - t0.QuadPart;
}

static DWORD WINAPI sampler(void *arg) {
    (void)arg;
    timeBeginPeriod(1);
    uint64_t next_write = 10000;
    while (!stop) {
        Sleep(1);
        AcquireSRWLockExclusive(&lock);
        for (LONG i = 0; i < ntargets; i++) cur_tag = target_tag[i], sample(i);
        if (mode == 3) frame_check();
        ReleaseSRWLockExclusive(&lock);
        if (total >= next_write) write_out(), next_write = total + 10000;  /* a killed run still leaves its numbers */
    }
    return 0;
}

static void finish(void) {
    stop = 1;
    Sleep(5);
    write_out();
    fprintf(stderr, "yw4: profile (%" PRIu64 " samples) in %s\n", total, out_path);
    if (nodes) fprintf(stderr, "yw4: profile: call stacks in %s (python -m tools.yw4.flame)\n", stacks_path);
}

static void setup(void) {
    const char *on = getenv("YW4_PROFILE");
    /* mode is published last (release): another thread that sees it >= 0 skips setup and uses keys/counts */
    int m = !on || !*on || *on == '0' ? 0 : !strcmp(on, "submit") ? 2 : !strcmp(on, "hitch") ? 3 : 1;
    if (getenv("YW4_PROFILE_HITCH_MS")) hitch_ms = strtoull(getenv("YW4_PROFILE_HITCH_MS"), NULL, 10);
    const char *from = getenv("YW4_PROFILE_FROM");
    if (from) from_frame = strtoull(from, NULL, 10);
    if (!m) {
        __atomic_store_n(&mode, 0, __ATOMIC_RELEASE);
        return;
    }
    HMODULE exe = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((uint8_t *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    exe_base = (uintptr_t)exe, exe_end = exe_base + nt->OptionalHeader.SizeOfImage;
    keys = calloc(PROFILE_SLOTS, sizeof *keys), counts = calloc(PROFILE_SLOTS, sizeof *counts);
    if (!keys || !counts) {
        __atomic_store_n(&mode, 0, __ATOMIC_RELEASE);
        return;
    }
    time_t now = time(NULL);
    struct tm tmv;
    localtime_s(&tmv, &now);
    char when[32];
    strftime(when, sizeof when, "%Y%m%d_%H%M%S", &tmv);
    snprintf(out_path, sizeof out_path, "work/perf/profile_%s.txt", when);
    snprintf(stacks_path, sizeof stacks_path, "work/perf/stacks_%s.txt", when);
    const char *stacks = getenv("YW4_PROFILE_STACKS");
    if (stacks && *stacks && *stacks != '0' && !(nodes = calloc(NODES, sizeof *nodes)))
        fprintf(stderr, "yw4: profile: no memory for the call stacks\n");
    atexit(finish);
    __atomic_store_n(&mode, m, __ATOMIC_RELEASE);
    CreateThread(NULL, 1 << 16, sampler, NULL, 0, NULL);
    fprintf(stderr, "yw4: profiling the %s thread(s) from frame %" PRIu64 "\n", m == 2 ? "submitting" : m == 3 ? "presenting (hitches only)" : "presenting",
            from_frame);
}

static _Thread_local int my_target;  /* its place in targets + 1 */

void yw4_profile_tag(uint64_t tag, const void *ret) {
    if (!my_target || !nodes) return;
    static uint64_t fn_offset;  /* one caller so far (the model renderer's hook), so one function */
    uint64_t at = __atomic_load_n(&fn_offset, __ATOMIC_RELAXED);
    if (!at) {
        DWORD64 base;
        RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry((DWORD64)(uintptr_t)ret, &base, NULL);
        if (!fn) return;
        at = base + fn->BeginAddress - exe_base;
        __atomic_store_n(&fn_offset, at, __ATOMIC_RELAXED);
    }
    /* read only while this thread is stopped: each store is whole */
    __atomic_store_n(&target_info[my_target - 1].tag, tag | AT_TAG, __ATOMIC_RELAXED);
    __atomic_store_n(&target_info[my_target - 1].tag_fn, at, __ATOMIC_RELAXED);
}

/* Adds the calling thread to the sampled ones (once) if it plays the role being profiled. */
void yw4_profile_thread(int role, uint64_t frame) {
    static _Thread_local int added;
    if (added || __atomic_load_n(&mode, __ATOMIC_ACQUIRE) == 0) return;
    if (__atomic_load_n(&mode, __ATOMIC_ACQUIRE) < 0) {
        static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
        BOOL pending;
        InitOnceBeginInitialize(&once, 0, &pending, NULL);
        if (pending) setup(), InitOnceComplete(&once, 0, NULL);
        if (!mode) return;
    }
    if (mode == 3 ? !(role & (YW4_ROLE_PRESENT | YW4_ROLE_SUBMIT | YW4_ROLE_ANY))
                  : (role == YW4_ROLE_PRESENT) != (mode == 1) || role == YW4_ROLE_ANY || frame < from_frame)
        return;
    const char *only = getenv("YW4_PROFILE_THREAD");
    if (only && *only && strtoull(only, NULL, 10) != yw4_thread_id()) return;
    added = 1;
    HANDLE h;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return;
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    AcquireSRWLockExclusive(&lock);
    if (ntargets < MAX_TARGETS) {
        my_target = (int)ntargets + 1;
        target_info[ntargets].guest = yw4_thread_id();
        target_info[ntargets].low = low, target_info[ntargets].high = high;
    }
    if (ntargets < MAX_TARGETS) target_tag[ntargets] = (uint64_t)(yw4_thread_id() & 0x7fff) << 48, targets[ntargets++] = h;
    ReleaseSRWLockExclusive(&lock);
}
#else
void yw4_profile_thread(int role, uint64_t frame) { (void)role, (void)frame; }
void yw4_profile_tag(uint64_t tag, const void *ret) { (void)tag, (void)ret; }
#endif
