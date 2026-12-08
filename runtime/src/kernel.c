/* The Horizon kernel as the recompiled sdk sees it (decisions 0014, 0015).
 *
 * The sdk talks to the kernel only through SVC instructions: arguments in x0-x7, result
 * code in w0, outputs in x1.. (Switchbrew "SVC"). Each one is implemented when the game
 * first reaches it; an unimplemented SVC stops with its number, as unimplemented imports
 * used to. LAS Recomp's kernel (github.com/peiikai/LASRecomp, runtime/kernel.c, MIT) was the
 * reference for argument layouts and result codes; Atmosphère's kernel (mesosphere) for
 * what the synchronisation calls do, step by step.
 *
 * Threads (decision 0015): every guest thread is a host thread with its own CPUState and
 * thread-local region. One lock (klock) guards all kernel and service state: every SVC
 * runs holding it, and a thread that blocks waits on its own host condition variable,
 * which releases the lock meanwhile. Guest code itself runs without the lock, truly in
 * parallel; priorities and core masks are recorded but the host schedules.
 *
 * YW4_TRACE_SVC=1 prints every call.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "host.h"
#include "ipc.h"
#include "kernel.h"
#include "nvn.h"
#include "yw4load.h"

/* Result codes (module 1, the kernel) */
#define R_OK 0u
#define R_INVALID_SIZE 0xCA01u
#define R_INVALID_ADDRESS 0xCC01u
#define R_OUT_OF_MEMORY 0xD001u
#define R_OUT_OF_RESOURCE 0xD201u
#define R_INVALID_PRIORITY 0xE001u
#define R_INVALID_HANDLE 0xE401u
#define R_TIMEOUT 0xEA01u
#define R_CANCELLED 0xEC01u
#define R_OUT_OF_RANGE 0xEE01u
#define R_INVALID_ENUM 0xF001u
#define R_INVALID_STATE 0xFA01u

#define WAITERS_BIT 0x40000000u  /* in a mutex word: other threads are waiting */

#define PSEUDO_CURRENT_THREAD 0xFFFF8000u
#define PSEUDO_CURRENT_PROCESS 0xFFFF8001u

#define PROGRAM_ID 0x010086C00AF7C000ull  /* Yo-kai Watch 4++ (CLAUDE.md) */
#define TOTAL_MEMORY 0xCD500000ull        /* application pool of a 4 GiB Switch */

static HostLock klock;

/* ---- memory map, for svcQueryMemory */

typedef struct {
    uint64_t addr, size;
    uint32_t type, perm;
} Region;

#define MAX_REGIONS 256
static Region regions[MAX_REGIONS];
static int nregions;

static void region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (nregions == MAX_REGIONS) {
        fprintf(stderr, "yw4: kernel: too many memory regions\n");
        yw4_exit(3, __FILE__, __LINE__);
    }
    int i = nregions++;
    while (i > 0 && regions[i - 1].addr > addr) {  /* kept sorted by address */
        regions[i] = regions[i - 1];
        i--;
    }
    regions[i] = (Region){addr, size, type, perm};
}

static void region_remove(uint64_t addr) {
    for (int i = 0; i < nregions; i++)
        if (regions[i].addr == addr) {
            memmove(&regions[i], &regions[i + 1], (size_t)(nregions - i - 1) * sizeof *regions);
            nregions--;
            return;
        }
}

/* The writable regions (heap, the modules' data, mappings), up to max: for memscan.c (YW4_MEMSCAN). Stacks and
 * thread-local regions are left out. */
int yw4_memory_rw_regions(uint64_t *addr, uint64_t *size, int max) {
    host_lock(&klock);
    int n = 0;
    for (int i = 0; i < nregions && n < max; i++)
        if (regions[i].perm == PERM_RW && regions[i].type != MEM_STACK && regions[i].type != MEM_THREAD_LOCAL)
            addr[n] = regions[i].addr, size[n] = regions[i].size, n++;
    host_unlock(&klock);
    return n;
}

/* svcQueryMemory's MemoryInfo: the region containing addr, or the unmapped gap around it. */
static void query_memory(uint64_t addr, uint64_t out) {
    struct {
        uint64_t addr, size;
        uint32_t type, attr, perm, ipc_refcount, device_refcount, pad;
    } info = {0};
    uint64_t gap_lo = 0, gap_hi = 1ull << 39;
    for (int i = 0; i < nregions; i++) {
        const Region *r = &regions[i];
        if (addr - r->addr < r->size) {
            info.addr = r->addr, info.size = r->size, info.type = r->type, info.perm = r->perm;
            memcpy(GPTR(out), &info, sizeof info);
            return;
        }
        if (r->addr + r->size <= addr) gap_lo = r->addr + r->size;
        else if (r->addr < gap_hi) gap_hi = r->addr;
    }
    info.addr = gap_lo, info.size = gap_hi - gap_lo;  /* MEM_UNMAPPED, no permissions */
    memcpy(GPTR(out), &info, sizeof info);
}

/* ---- heap */

static uint64_t heap_size;

static uint32_t set_heap_size(uint64_t size) {
    if (size % 0x200000 || size > YW4_HEAP_SIZE) return R_INVALID_SIZE;
    if (size > heap_size && yw4_commit(YW4_HEAP_BASE + heap_size, size - heap_size)) return R_OUT_OF_MEMORY;
    if (size < heap_size) yw4_decommit(YW4_HEAP_BASE + size, heap_size - size);
    heap_size = size;
    region_remove(YW4_HEAP_BASE);
    if (size) region_add(YW4_HEAP_BASE, size, MEM_HEAP, PERM_RW);
    return R_OK;
}

/* ---- threads */

typedef enum {
    WAIT_NONE,
    WAIT_SYNC,     /* WaitSynchronization: for one of wait_objs to be signalled */
    WAIT_LOCK,     /* ArbitrateLock: for the mutex at addr to be handed over */
    WAIT_CONDVAR,  /* WaitProcessWideKeyAtomic: for a signal on the key at addr */
    WAIT_ADDRESS,  /* WaitForAddress: for SignalToAddress on addr */
} WaitKind;

#define MAX_WAIT_OBJECTS 0x40  /* Horizon's limit for WaitSynchronization */

typedef struct KThread KThread;
struct KThread {
    KObject obj;
    uint64_t id;
    int32_t priority, core;
    CPUState *ctx;
    uint64_t entry, tlr;
    int slot;            /* index of its thread-local region */
    int started, exited, handle_closed;
    HostCond cond;
    /* The current wait (klock held for all of these). */
    WaitKind wait;
    int woken;
    int forever;         /* the wait has no timeout: not counted in nrunnable meanwhile */
    uint32_t result;     /* what the wait ends with */
    int32_t index;       /* WAIT_SYNC: which object */
    uint64_t seq;        /* order of arrival, for FIFO among equal priorities */
    uint64_t addr;       /* WAIT_LOCK: mutex; WAIT_CONDVAR: key; WAIT_ADDRESS: address */
    uint64_t mutex;      /* WAIT_CONDVAR: the mutex to take back when signalled */
    uint32_t tag;        /* WAIT_LOCK/WAIT_CONDVAR: the value that marks this thread as owner */
    int cancel_pending;  /* CancelSynchronization while not in WAIT_SYNC */
    KObject *objs[MAX_WAIT_OBJECTS];
    int32_t nobjs;
    KThread *next;       /* all threads */
    void *host;          /* the host thread, for its CPU time (performance log) */
    int64_t cpu_last;    /* its CPU time at the last report */
    int roles;           /* YW4_ROLE_* seen on it */
};

/* Thread-local regions: one 4 KiB page per thread slot (Horizon packs 0x200-byte regions
 * eight to a page; a page each is simpler and the guest can't tell). */
#define MAX_THREADS 256
#define TLR_STRIDE 0x1000ull
static KThread *slots[MAX_THREADS];

#define GUEST_THREAD_HOST_STACK (16u << 20)  /* host stack per guest thread: reserved, not committed */

static KThread *threads;            /* every thread not yet freed */
static KThread main_thread;
static uint64_t next_thread_id = 1, next_seq;
static int nrunnable;               /* started, not exited, not in a wait without timeout */
static _Thread_local KThread *cur;  /* the guest thread this host thread runs */

/* ---- handles */

#define MAX_HANDLES 4096
static KObject *handles[MAX_HANDLES];

uint32_t yw4_handle_new(KObject *o) {
    for (uint32_t i = 1; i < MAX_HANDLES; i++)
        if (!handles[i]) {
            handles[i] = o;
            return 0x100 + i;
        }
    fprintf(stderr, "yw4: kernel: out of handles\n");
    yw4_exit(3, __FILE__, __LINE__);
}

KObject *yw4_handle_get(uint32_t h) {
    if (h == PSEUDO_CURRENT_THREAD) return &cur->obj;
    return h - 0x100 < MAX_HANDLES ? handles[h - 0x100] : NULL;
}

void yw4_handle_close(uint32_t h) {
    if (h - 0x100 < MAX_HANDLES) handles[h - 0x100] = NULL;
}

static KThread *thread_get(uint32_t h) {
    KObject *o = yw4_handle_get(h);
    return o && o->type == KOBJ_THREAD ? (KThread *)o : NULL;
}

static uint32_t *u32p(uint64_t a) { return GPTR(a); }

/* The guest call stack, from the frame-pointer chain (x29 -> [previous x29, return address]). */
static void backtrace(const CPUState *ctx) {
    char where[48];
    uint64_t fp = ctx->x[29];
    fprintf(stderr, "     guest backtrace:\n");
    for (int i = 0; i < 16 && fp >= YW4_GUEST_LO && fp < YW4_GUEST_HI && !(fp & 7); i++) {
        uint64_t ret = *(const uint64_t *)GPTR(fp + 8);
        if (!ret) break;
        fprintf(stderr, "       %s\n", yw4_describe(ret - 4, where));
        fp = *(const uint64_t *)GPTR(fp);
    }
}

/* YW4_WATCHW: a write to the watched bytes, on the writing thread (host.c watchpoint) */
static void write_watch_report(uint64_t pc, uint64_t addr) {
    char where[48];
    /* the pc also relative to a function of ours, so llvm-nm on yw4.exe can name the recompiled function */
    fprintf(stderr, "yw4: write to %#" PRIx64 " by guest thread %" PRIu64 " (host pc %#" PRIx64 " = yw4_describe%+lld)\n",
            addr, cur ? cur->id : 0, pc, (long long)(pc - (uint64_t)(uintptr_t)&yw4_describe));
    if (!cur) return;
    uint64_t st[12];
    int k = yw4_call_stack(cur->ctx, st, 12);
    for (int i = 0; i < k; i++) fprintf(stderr, "       %s\n", yw4_describe(st[i] - 4, where));
}

int yw4_write_watch_arm(uint64_t addr, uint64_t size) {
    int r = host_write_watch(addr, size, write_watch_report);
    fprintf(stderr, "yw4: write watch on %#" PRIx64 " (%" PRIu64 " bytes) %s\n", addr, size, r ? "failed" : "armed");
    return r;
}

/* YW4_TRACE_AI (ai_trace.c): a read of the watched bytes, on the reading guest thread: who reads them, and its callers */
static void read_watch_report(uint64_t pc, uint64_t addr) {
    char where[48];
    fprintf(stderr, "yw4: ai: read of %#" PRIx64 " by guest thread %" PRIu64 " (host pc %#" PRIx64 " = yw4_describe%+lld)\n",
            addr, cur ? cur->id : 0, pc, (long long)(pc - (uint64_t)(uintptr_t)&yw4_describe));
    if (!cur) return;
    uint64_t st[12];
    int k = yw4_call_stack(cur->ctx, st, 12);
    for (int i = 0; i < k; i++) fprintf(stderr, "       %s\n", yw4_describe(st[i] - 4, where));
}

int yw4_read_watch_arm(uint64_t addr, uint64_t size, long reports) {
    int r = host_read_watch(addr, size, reports, read_watch_report);
    fprintf(stderr, "yw4: ai: read watch on %#" PRIx64 " (%" PRIu64 " bytes, %ld reports) %s\n", addr, size, reports,
            r ? "failed" : "armed");
    return r;
}

int yw4_call_stack(const CPUState *ctx, uint64_t *out, int n) {
    uint64_t fp = ctx->x[29];
    int k = 0;
    if (k < n) out[k++] = ctx->x[30];  /* the caller of a native function: its return address */
    for (; k < n && fp >= YW4_GUEST_LO && fp < YW4_GUEST_HI && !(fp & 7); k++) {
        uint64_t ret = *(const uint64_t *)GPTR(fp + 8);
        if (!ret) break;
        out[k] = ret;
        fp = *(const uint64_t *)GPTR(fp);
    }
    return k;
}

/* ---- host crashes (a bad guest pointer, or a runtime bug): say where the guest was */

static void report_crash(const char *what, uint64_t pc, uint64_t addr) {
    fprintf(stderr, "yw4: crash: %s at host pc %#" PRIx64 ", address %#" PRIx64 "\n", what, pc, addr);
    if (cur) yw4_stop();  /* the guest thread and its backtrace */
    yw4_exit(3, __FILE__, __LINE__);
}

void yw4_kernel_lock(void) { host_lock(&klock); }
void yw4_kernel_unlock(void) { host_unlock(&klock); }

_Noreturn void yw4_stop(void) {
    fprintf(stderr, "     on thread %" PRIu64 "\n", cur->id);
    backtrace(cur->ctx);
    yw4_exit(3, __FILE__, __LINE__);
}

/* ---- waiting and waking (klock held) */

static int is_signaled(const KObject *o) {
    if (o->type == KOBJ_EVENT) return ((const KEvent *)o)->signaled;
    return ((const KThread *)o)->exited;  /* KOBJ_THREAD: WaitSynchronization only accepts these two */
}

/* Ends t's wait with `result`; it runs again once it gets klock. */
static void end_wait(KThread *t, uint32_t result) {
    if (t->forever) {  /* runnable from now on, even before it gets klock back */
        t->forever = 0;
        nrunnable++;
    }
    t->wait = WAIT_NONE;
    t->result = result;
    t->woken = 1;
    host_cond_signal(&t->cond);
}

/* t would be served before u: higher priority (lower number), then first come. */
static int before(const KThread *t, const KThread *u) {
    return t->priority != u->priority ? t->priority < u->priority : t->seq < u->seq;
}

/* The best thread waiting as `kind` on `addr`, and how many wait so (NULL, 0 if none). */
static KThread *first_waiter(WaitKind kind, uint64_t addr, int *count) {
    KThread *best = NULL;
    int n = 0;
    for (KThread *t = threads; t; t = t->next)
        if (t->wait == kind && t->addr == addr) {
            n++;
            if (!best || before(t, best)) best = t;
        }
    if (count) *count = n;
    return best;
}

static const char *const wait_names[] = {"running", "WaitSynchronization", "ArbitrateLock (mutex)",
                                         "WaitProcessWideKeyAtomic (condition variable)", "WaitForAddress"};

/* Every guest thread waits for something only another guest thread could do: nothing will
 * ever run again. (Waits on host-signalled events, like vsync, don't count: a host thread
 * ends them.) So this is a real deadlock, or a missing kernel/service feature: stop and show
 * where everyone is. */
static _Noreturn void all_blocked(void) {
    fprintf(stderr, "yw4: kernel: every guest thread waits forever:\n");
    for (KThread *t = threads; t; t = t->next) {
        if (!t->started || t->exited) continue;
        fprintf(stderr, "   thread %" PRIu64 " (priority %d): %s", t->id, t->priority, wait_names[t->wait]);
        if (t->wait != WAIT_NONE && t->wait != WAIT_SYNC) fprintf(stderr, " at %#" PRIx64, t->addr);
        fprintf(stderr, "\n");
        backtrace(t->ctx);
    }
    yw4_exit(3, __FILE__, __LINE__);
}

/* YW4_DUMP_THREADS_AT=<seconds>[,<seconds>...]: at those times after start, print every
 * guest thread, what it waits for and its call stack (from its registers at its last
 * system call: exact for waiting threads, approximate for running ones). */
static void dump_threads(void) {
    fprintf(stderr, "yw4: kernel: threads at %.1f s:\n", (double)host_now_ns() / 1e9);
    for (KThread *t = threads; t; t = t->next) {
        if (!t->started || t->exited) continue;
        fprintf(stderr, "   thread %" PRIu64 " (priority %d): %s", t->id, t->priority, wait_names[t->wait]);
        if (t->wait != WAIT_NONE && t->wait != WAIT_SYNC) fprintf(stderr, " at %#" PRIx64, t->addr);
        fprintf(stderr, "\n");
        backtrace(t->ctx);
    }
}

static void dump_threads_thread(void *arg) {
    const char *s = arg;
    int64_t start = host_now_ns();
    while (*s) {
        char *e;
        double at = strtod(s, &e);
        if (e == s) break;
        int64_t due = start + (int64_t)(at * 1e9) - host_now_ns();
        if (due > 0) host_sleep_ns(due);
        host_lock(&klock);
        dump_threads();
        host_unlock(&klock);
        s = *e == ',' ? e + 1 : e;
    }
}

void yw4_dump_threads_start(void) {
    const char *s = getenv("YW4_DUMP_THREADS_AT");
    if (s && *s) host_thread_start(dump_threads_thread, (void *)s, 1 << 16);
}

/* Blocks the current thread in the wait it has set up, for at most timeout_ns (< 0: no
 * limit). Returns the result its waker gave, or R_TIMEOUT. host_can_wake: a host thread may
 * end this wait (a host-signalled event), so it doesn't count as blocked forever. */
static uint32_t wait_current_ex(int64_t timeout_ns, int host_can_wake) {
    KThread *t = cur;
    t->woken = 0;
    t->seq = next_seq++;
    int forever = timeout_ns < 0;
    int64_t deadline = forever ? 0 : host_now_ns() + timeout_ns;
    t->forever = forever && !host_can_wake;
    if (t->forever && --nrunnable == 0) all_blocked();
    while (!t->woken) {
        int64_t left = forever ? -1 : deadline - host_now_ns();
        if (!forever && left <= 0) break;
        host_cond_wait(&t->cond, &klock, left);
    }
    if (!t->woken) {  /* timed out: leaving whatever list it was on is just this */
        t->wait = WAIT_NONE;
        t->result = R_TIMEOUT;
    }
    return t->result;
}

static uint32_t wait_current(int64_t timeout_ns) { return wait_current_ex(timeout_ns, 0); }

/* An object became signalled: wake everyone waiting on it. */
static void wake_sync_waiters(const KObject *o) {
    for (KThread *t = threads; t; t = t->next)
        if (t->wait == WAIT_SYNC)
            for (int32_t i = 0; i < t->nobjs; i++)
                if (t->objs[i] == o) {
                    t->index = i;
                    end_wait(t, R_OK);
                    break;
                }
}

static uint32_t wait_synchronization(uint64_t handles_addr, int32_t n, int64_t timeout, int32_t *index) {
    KThread *t = cur;
    if (n < 0 || n > MAX_WAIT_OBJECTS) return R_OUT_OF_RANGE;
    const uint32_t *hs = GPTR(handles_addr);
    for (int32_t i = 0; i < n; i++) {
        KObject *o = yw4_handle_get(hs[i]);
        if (!o) return R_INVALID_HANDLE;
        if (o->type != KOBJ_EVENT && o->type != KOBJ_THREAD) {
            fprintf(stderr, "yw4: kernel: WaitSynchronization on a handle of kind %d: not implemented\n", o->type);
            yw4_exit(3, __FILE__, __LINE__);
        }
        t->objs[i] = o;
    }
    if (t->cancel_pending) {
        t->cancel_pending = 0;
        return R_CANCELLED;
    }
    for (int32_t i = 0; i < n; i++)
        if (is_signaled(t->objs[i])) {
            *index = i;
            return R_OK;
        }
    if (timeout == 0) return R_TIMEOUT;
    int host_can_wake = 0;
    for (int32_t i = 0; i < n; i++)
        if (t->objs[i]->type == KOBJ_EVENT && ((KEvent *)t->objs[i])->host_signalled) host_can_wake = 1;
    t->nobjs = n;
    t->wait = WAIT_SYNC;
    uint32_t r = wait_current_ex(timeout, host_can_wake);
    *index = r == R_OK ? t->index : -1;
    return r;
}

/* ---- the thread's life */

static uint64_t tlr_address(int slot) { return YW4_TLR_BASE + (uint64_t)slot * TLR_STRIDE; }

static int tlr_alloc(KThread *t) {
    for (int i = 0; i < MAX_THREADS; i++)
        if (!slots[i]) {
            if (yw4_commit(tlr_address(i), TLR_STRIDE)) return -1;
            memset(GPTR(tlr_address(i)), 0, TLR_STRIDE);  /* a reused slot starts clean too */
            slots[i] = t;
            t->slot = i;
            t->tlr = tlr_address(i);
            return 0;
        }
    return -1;
}

/* Frees a thread once it has exited and its handle is closed: nothing can refer to it. */
static void thread_free_if_done(KThread *t) {
    if (!t->exited || !t->handle_closed || t == &main_thread) return;
    for (KThread **p = &threads; *p; p = &(*p)->next)
        if (*p == t) {
            *p = t->next;
            break;
        }
    slots[t->slot] = NULL;
    /* exited: the host thread is past its last use of t, and nobody else waits on t->cond */
    host_thread_release(t->host);
    host_cond_destroy(&t->cond);
    free(t->ctx);
    free(t);
}

static void thread_exit(KThread *t) {
    t->exited = 1;
    nrunnable--;
    wake_sync_waiters(&t->obj);  /* a thread's handle is signalled when it ends */
    if (nrunnable == 0) {
        for (KThread *u = threads; u; u = u->next)
            if (u->started && !u->exited) all_blocked();  /* the others all wait forever */
    }
    thread_free_if_done(t);
}

/* ExitThread leaves the guest code through a jump back to the thread's host entry
 * (setjmp/longjmp of the C library: see decision 0018 for why not __builtin_setjmp). */
static _Thread_local jmp_buf *exit_jump;

static void thread_main(void *p) {
    KThread *t = p;
    jmp_buf jump;
    cur = t;
    void *self = host_thread_self();
    host_lock(&klock);  /* t->host and t->priority are read under klock (SetThreadPriority, the CPU report) */
    t->host = self;
    int prio = t->priority;
    host_unlock(&klock);
    host_thread_set_priority(self, prio);
    exit_jump = &jump;
    yw4_profile_thread(YW4_ROLE_ANY, 0);  /* YW4_PROFILE=hitch samples them all */
    if (setjmp(jump) == 0) {
        yw4_resolve(t->entry)(t->ctx);
        host_lock(&klock);  /* the entry function returned: the thread ends as if by ExitThread */
        thread_exit(t);
        host_unlock(&klock);
    }
    /* Here after ExitThread too, which already did thread_exit; t may be freed by now. */
}

static uint32_t create_thread(uint64_t entry, uint64_t arg, uint64_t stack_top, int32_t priority, int32_t core,
                              uint32_t *handle) {
    if (priority < 0 || priority > 63) return R_INVALID_PRIORITY;
    if (core == -2) core = main_thread.core;  /* the process's ideal core */
    if (core < 0 || core > 2) {
        fprintf(stderr, "yw4: kernel: CreateThread on core %d: not implemented\n", core);
        yw4_exit(3, __FILE__, __LINE__);
    }
    KThread *t = calloc(1, sizeof *t);
    CPUState *ctx = calloc(1, sizeof *ctx);
    if (!t || !ctx || tlr_alloc(t)) {
        free(t), free(ctx);
        return R_OUT_OF_RESOURCE;
    }
    t->obj.type = KOBJ_THREAD;
    t->id = next_thread_id++;
    t->priority = priority, t->core = core;
    t->entry = entry;
    t->ctx = ctx;
    host_cond_init(&t->cond);
    ctx->x[0] = arg;
    ctx->sp = stack_top & ~15ull;
    ctx->tpidrro_el0 = t->tlr;
    t->next = threads;
    threads = t;
    *handle = yw4_handle_new(&t->obj);
    return R_OK;
}

static uint32_t start_thread(uint32_t handle) {
    KThread *t = thread_get(handle);
    if (!t) return R_INVALID_HANDLE;
    if (t->started) return R_INVALID_STATE;
    t->started = 1;
    nrunnable++;
    if (host_thread_start(thread_main, t, GUEST_THREAD_HOST_STACK)) {
        fprintf(stderr, "yw4: kernel: cannot start a host thread\n");
        yw4_exit(3, __FILE__, __LINE__);
    }
    return R_OK;
}

void yw4_thread_role(int role) {
    if (cur) cur->roles |= role;
}

uint64_t yw4_thread_id(void) { return cur ? cur->id : 0; }

/* One line per guest thread that used CPU since the last call: its share of one core over
   `interval_ns`, entry point, priority, core and roles. For the performance summary. */
void yw4_thread_cpu_report(FILE *f, int64_t interval_ns) {
    host_lock(&klock);
    for (KThread *t = threads; t; t = t->next) {
        if (!t->host || t->exited) continue;
        int64_t now = host_thread_cpu_ns(t->host), used = now - t->cpu_last;
        t->cpu_last = now;
        if (interval_ns <= 0 || used * 100 < interval_ns) continue;  /* under 1% */
        fprintf(f, "    thread %" PRIu64 ": %3.0f%% of a core  entry %#" PRIx64 " prio %d core %d%s%s\n", t->id,
                100.0 * (double)used / (double)interval_ns, t->entry, t->priority, t->core,
                t->roles & YW4_ROLE_PRESENT ? "  [presents]" : "", t->roles & YW4_ROLE_SUBMIT ? "  [submits GPU work]" : "");
    }
    host_unlock(&klock);
}

static void svc_env_init(void);

uint32_t yw4_kernel_init(CPUState *ctx, uint64_t stack, uint64_t stack_size) {
    host_lock_init(&klock);
    svc_env_init();
    host_install_crash_handler(report_crash);
    host_timer_init();
    for (size_t i = 0; i < yw4_nmodules; i++) {  /* as Horizon maps an NSO: three regions */
        const Yw4Module *m = &yw4_modules[i];
        uint64_t b = *m->base;
        region_add(b, m->ro_offset, MEM_CODE_STATIC, PERM_RX);                                  /* .text */
        region_add(b + m->ro_offset, m->data_offset - m->ro_offset, MEM_CODE_STATIC, PERM_R);    /* .rodata */
        region_add(b + m->data_offset, m->mem_size - m->data_offset, MEM_CODE_MUTABLE, PERM_RW); /* .data, .bss */
    }
    region_add(stack, stack_size, MEM_STACK, PERM_RW);
    /* The heap's and the thread-local regions' ranges first, then everything else that is
     * free: later mappings are commits (reserved at main() entry if not already). */
    /* the heap with write tracking: the draw path re-uploads textures the CPU wrote (0021) */
    if (yw4_guest_memory_init()) {
        fprintf(stderr, "yw4: kernel: cannot reserve the heap and thread-local regions\n");
        yw4_exit(3, __FILE__, __LINE__);
    }
    region_add(YW4_TLR_BASE, MAX_THREADS * TLR_STRIDE, MEM_THREAD_LOCAL, PERM_RW);
    yw4_dump_threads_start();

    KThread *t = &main_thread;
    t->obj.type = KOBJ_THREAD;
    t->id = next_thread_id++;
    t->priority = (int32_t)yw4_main_priority;
    t->core = 0;  /* the NPDM's default core */
    t->ctx = ctx;
    t->started = 1;
    host_cond_init(&t->cond);
    if (tlr_alloc(t)) {
        fprintf(stderr, "yw4: kernel: cannot make the main thread's thread-local region\n");
        yw4_exit(3, __FILE__, __LINE__);
    }
    ctx->tpidrro_el0 = t->tlr;
    threads = t;
    nrunnable = 1;
    cur = t;
    t->host = host_thread_self();
    host_thread_set_priority(t->host, t->priority);
    return yw4_handle_new(&t->obj);
}

/* ---- events */

KEvent *yw4_event_new(uint32_t *handle) {
    KEvent *e = calloc(1, sizeof *e);
    if (!e) yw4_exit(3, __FILE__, __LINE__);
    e->obj.type = KOBJ_EVENT;
    *handle = yw4_handle_new(&e->obj);
    return e;
}

void yw4_event_signal_from_host(KEvent *e) {
    host_lock(&klock);
    yw4_event_signal(e);
    host_unlock(&klock);
}

void yw4_event_signal(KEvent *e) {
    e->signaled = 1;
    wake_sync_waiters(&e->obj);
}
void yw4_event_clear(KEvent *e) { e->signaled = 0; }

static KEvent *event_get(uint32_t h) {
    KObject *o = yw4_handle_get(h);
    return o && o->type == KOBJ_EVENT ? (KEvent *)o : NULL;
}

/* ---- shared memory */

KSharedMemory *yw4_shared_memory_new(uint64_t size, void (*on_map)(KSharedMemory *), uint32_t *handle) {
    KSharedMemory *m = calloc(1, sizeof *m);
    if (!m) yw4_exit(3, __FILE__, __LINE__);
    m->obj.type = KOBJ_SHARED_MEMORY;
    m->size = size;
    m->on_map = on_map;
    *handle = yw4_handle_new(&m->obj);
    return m;
}

static uint32_t map_shared_memory(uint32_t handle, uint64_t addr, uint64_t size) {
    KObject *o = yw4_handle_get(handle);
    if (!o || o->type != KOBJ_SHARED_MEMORY) return R_INVALID_HANDLE;
    KSharedMemory *m = (KSharedMemory *)o;
    if (size != m->size || addr & 0xFFF) return R_INVALID_SIZE;
    if (yw4_commit(addr, size)) {  /* the game chose a free range (reserved at start-up): put memory there */
        fprintf(stderr, "yw4: kernel: cannot map shared memory at %#" PRIx64 "\n", addr);
        yw4_exit(3, __FILE__, __LINE__);
    }
    region_add(addr, size, MEM_SHARED, PERM_RW);
    m->guest_addr = addr;
    if (m->on_map) m->on_map(m);
    return R_OK;
}

/* ---- transfer memory */

static uint32_t create_transfer_memory(uint64_t addr, uint64_t size, uint32_t perm, uint32_t *handle) {
    if ((addr | size) & 0xFFF || !size) return R_INVALID_SIZE;
    if (perm != PERM_NONE && perm != PERM_R && perm != PERM_RW) return R_INVALID_ENUM;  /* InvalidNewMemoryPermission */
    KTransferMemory *m = calloc(1, sizeof *m);
    if (!m) yw4_exit(3, __FILE__, __LINE__);
    m->obj.type = KOBJ_TRANSFER_MEMORY;
    m->addr = addr, m->size = size, m->perm = perm;
    *handle = yw4_handle_new(&m->obj);
    return R_OK;
}

/* ---- mutexes and condition variables (mesosphere KConditionVariable)
 *
 * The sdk's mutex is a word in guest memory: 0 = free, else the owner's tag (its thread
 * handle), with WAITERS_BIT once someone waits. Taking and releasing a free mutex is pure
 * guest code (exclusive load/store, decision 0009); the kernel is only called when there is
 * contention. A condition variable is a key word: 1 while someone may be waiting. Guest
 * code writes these words concurrently, so the kernel changes them atomically too. */

/* ArbitrateUnlock and the first half of WaitProcessWideKeyAtomic: hand the mutex to its
 * best waiter (WAITERS_BIT kept if others still wait), or free it. */
static void release_lock(uint64_t mutex) {
    int n;
    KThread *next = first_waiter(WAIT_LOCK, mutex, &n);
    __atomic_store_n(u32p(mutex), next ? next->tag | (n > 1 ? WAITERS_BIT : 0) : 0, __ATOMIC_SEQ_CST);
    if (next) end_wait(next, R_OK);
}

static uint32_t arbitrate_lock(uint32_t owner, uint64_t mutex, uint32_t tag) {
    if (mutex & 3) return R_INVALID_ADDRESS;
    /* Wait only if the word still says "owner, with waiters"; otherwise it changed in the
     * meantime and the guest tries again. The word first, then the handle, as mesosphere: the
     * owner may have unlocked, exited and had its handle closed since the guest read the word. */
    if (__atomic_load_n(u32p(mutex), __ATOMIC_SEQ_CST) != (owner | WAITERS_BIT)) return R_OK;
    if (!thread_get(owner)) return R_INVALID_HANDLE;
    cur->wait = WAIT_LOCK;
    cur->addr = mutex;
    cur->tag = tag;
    return wait_current(-1);
}

static uint32_t wait_condvar(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    if (mutex & 3) return R_INVALID_ADDRESS;
    release_lock(mutex);
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);  /* "someone waits" */
    if (timeout == 0) return R_TIMEOUT;
    cur->wait = WAIT_CONDVAR;
    cur->addr = key;
    cur->mutex = mutex;
    cur->tag = tag;
    /* On a timeout the mutex is NOT held: the sdk takes it again itself (as libnx does). */
    return wait_current(timeout);
}

/* A signalled condition-variable waiter takes its mutex back: at once if it is free, else
 * it becomes a waiter of the mutex (and the owner's unlock will call the kernel). */
static void condvar_wake(KThread *t) {
    uint32_t *word = u32p(t->mutex);
    uint32_t v = __atomic_load_n(word, __ATOMIC_SEQ_CST);
    for (;;) {
        uint32_t want = v ? v | WAITERS_BIT : t->tag;
        if (__atomic_compare_exchange_n(word, &v, want, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
    }
    if (!v) {
        end_wait(t, R_OK);
    } else if (!thread_get(v & ~WAITERS_BIT)) {
        end_wait(t, R_INVALID_STATE);  /* the word names no thread */
    } else {
        t->wait = WAIT_LOCK;  /* keeps waiting, same deadline; joins the mutex's queue now */
        t->addr = t->mutex;
        t->seq = next_seq++;
    }
}

static void signal_condvar(uint64_t key, int32_t count) {
    for (int32_t n = 0; count <= 0 || n < count; n++) {
        KThread *t = first_waiter(WAIT_CONDVAR, key, NULL);
        if (!t) break;
        condvar_wake(t);
    }
    if (!first_waiter(WAIT_CONDVAR, key, NULL)) __atomic_store_n(u32p(key), 0, __ATOMIC_SEQ_CST);
}

/* ---- address arbiter (mesosphere KAddressArbiter): wait while a word has some value */

static uint32_t wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    if (addr & 3) return R_INVALID_ADDRESS;
    int32_t *word = GPTR(addr);
    switch (type) {
    case 0:  /* WaitIfLessThan */
        if (__atomic_load_n(word, __ATOMIC_SEQ_CST) >= value) return R_INVALID_STATE;
        break;
    case 1: {  /* DecrementAndWaitIfLessThan */
        int32_t v = __atomic_load_n(word, __ATOMIC_SEQ_CST);
        do
            if (v >= value) return R_INVALID_STATE;
        while (!__atomic_compare_exchange_n(word, &v, v - 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        break;
    }
    case 2:  /* WaitIfEqual */
        if (__atomic_load_n(word, __ATOMIC_SEQ_CST) != value) return R_INVALID_STATE;
        break;
    default:
        return R_INVALID_ENUM;
    }
    if (timeout == 0) return R_TIMEOUT;
    cur->wait = WAIT_ADDRESS;
    cur->addr = addr;
    return wait_current(timeout);
}

static uint32_t signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    if (addr & 3) return R_INVALID_ADDRESS;
    int32_t *word = GPTR(addr);
    switch (type) {
    case 0:  /* Signal */
        break;
    case 1: {  /* SignalAndIncrementIfEqual */
        int32_t v = value;
        if (!__atomic_compare_exchange_n(word, &v, value + 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return R_INVALID_STATE;
        break;
    }
    case 2: {  /* SignalAndModifyByWaitingCountIfEqual: the new value depends on who waits, as in
                * mesosphere's KAddressArbiter (read 2026-10-21): with waiters, -1 if this signal wakes
                * them all, else unchanged; with none, +1 */
        int n;
        first_waiter(WAIT_ADDRESS, addr, &n);
        int32_t new_value = !n ? value + 1 : count <= 0 || n <= count ? value - 1 : value;
        int32_t v = value;
        if (new_value != value
                ? !__atomic_compare_exchange_n(word, &v, new_value, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
                : __atomic_load_n(word, __ATOMIC_SEQ_CST) != value)
            return R_INVALID_STATE;
        break;
    }
    default:
        return R_INVALID_ENUM;
    }
    for (int32_t n = 0; count <= 0 || n < count; n++) {
        KThread *t = first_waiter(WAIT_ADDRESS, addr, NULL);
        if (!t) break;
        end_wait(t, R_OK);
    }
    return R_OK;
}

/* ---- the rest */

static void sleep_thread(int64_t ns) {
    host_unlock(&klock);  /* nothing to wake it: sleep without holding the kernel */
    if (ns <= 0) host_yield();  /* 0, -1, -2: the yield variants */
    else yw4_host_sleep_ns(ns);
    host_lock(&klock);
}

static uint64_t entropy(uint64_t which) {
    /* Fixed for now, so runs are reproducible; real entropy can come later. */
    return 0x9E3779B97F4A7C15ull * (which + 1) ^ 0x5D5E2B1C3A4F6E7Dull;
}

static uint32_t get_info(uint32_t id0, uint32_t handle, uint64_t id1, uint64_t *out) {
    (void)handle;
    switch (id0) {
    case 0: *out = 0xF; return R_OK;                         /* CoreMask */
    case 1: *out = 0xFFFFFFFFFFFFFFFFull; return R_OK;       /* PriorityMask */
    case 2: *out = YW4_ALIAS_BASE; return R_OK;
    case 3: *out = YW4_ALIAS_SIZE; return R_OK;
    case 4: *out = YW4_HEAP_BASE; return R_OK;
    case 5: *out = YW4_HEAP_SIZE; return R_OK;
    case 6: case 21: *out = TOTAL_MEMORY; return R_OK;      /* Total(NonSystem)MemorySize */
    case 7: case 22: {                                      /* Used(NonSystem)MemorySize */
        uint64_t used = heap_size;
        for (size_t i = 0; i < yw4_nmodules; i++) used += yw4_modules[i].mem_size;
        *out = used + yw4_main_stack_size;
        return R_OK;
    }
    case 8: *out = 0; return R_OK;                           /* DebuggerAttached */
    case 9: *out = 0; return R_OK;                           /* ResourceLimit: none */
    case 11: *out = entropy(id1); return R_OK;               /* RandomEntropy, subtype 0..3 */
    case 12: *out = YW4_GUEST_LO; return R_OK;               /* AslrRegion */
    case 13: *out = YW4_GUEST_HI - YW4_GUEST_LO; return R_OK;
    case 14: *out = YW4_STACK_BASE; return R_OK;             /* StackRegion */
    case 15: *out = YW4_STACK_SIZE; return R_OK;
    case 16: case 17: *out = 0; return R_OK;                 /* SystemResourceSize total/used */
    case 18: *out = PROGRAM_ID; return R_OK;
    case 20: *out = 0; return R_OK;                          /* UserExceptionContextAddress */
    default:
        fprintf(stderr, "yw4: kernel: GetInfo(%u, %#x, %#" PRIx64 ") not implemented\n", id0, handle, id1);
        yw4_exit(3, __FILE__, __LINE__);
    }
}

/* Memory SVCs (heap, map/unmap, query, shared/transfer memory); returns 1 if handled. */
static int svc_memory(uint64_t *x, uint32_t imm) {
    switch (imm) {
    case 0x01: {  /* SetHeapSize(_, size) -> address */
        uint32_t r = set_heap_size(x[1]);
        x[0] = r;
        x[1] = r == R_OK ? YW4_HEAP_BASE : 0;
        return 1;
    }
    case 0x04:  /* MapMemory(dst, src, size): dst aliases src, src is inaccessible meanwhile */
    case 0x05: {  /* UnmapMemory(dst, src, size) */
        uint64_t dst = x[0], src = x[1], size = x[2];
        if ((dst | src | size) & 0xFFF || !size) { x[0] = R_INVALID_SIZE; return 1; }
        if (imm == 0x04) {
            /* Copying is equivalent to aliasing: nothing may touch src until UnmapMemory. */
            if (yw4_commit(dst, size)) {
                fprintf(stderr, "yw4: kernel: MapMemory: cannot map %#" PRIx64 " bytes at %#" PRIx64 "\n", size, dst);
                yw4_exit(3, __FILE__, __LINE__);
            }
            memcpy(GPTR(dst), GPTR(src), size);
            region_add(dst, size, dst - YW4_STACK_BASE < YW4_STACK_SIZE ? MEM_STACK : MEM_ALIAS, PERM_RW);
        } else {
            memcpy(GPTR(src), GPTR(dst), size);
            yw4_decommit(dst, size);
            region_remove(dst);
        }
        x[0] = R_OK;
        return 1;
    }
    case 0x06:  /* QueryMemory(MemoryInfo *out, PageInfo *_, addr) -> page info */
        query_memory(x[2], x[0]);
        x[0] = R_OK;
        x[1] = 0;
        return 1;
    case 0x13:  /* MapSharedMemory(handle, address, size, permission) */
        x[0] = map_shared_memory((uint32_t)x[0], x[1], x[2]);
        return 1;
    case 0x15: {  /* CreateTransferMemory(_, address, size, permission) -> handle */
        uint32_t h = 0;
        x[0] = create_transfer_memory(x[1], x[2], (uint32_t)x[3], &h);
        x[1] = h;
        return 1;
    }
    default:
        return 0;
    }
}

/* Thread lifecycle and attribute SVCs; returns 1 if handled (0x0A ExitThread does not return). */
static int svc_thread(uint64_t *x, uint32_t imm) {
    switch (imm) {
    case 0x08: {  /* CreateThread(_, entry, argument, stack top, priority, core) -> handle */
        uint32_t h = 0;
        x[0] = create_thread(x[1], x[2], x[3], (int32_t)x[4], (int32_t)x[5], &h);
        x[1] = h;
        return 1;
    }
    case 0x09:  /* StartThread(handle) */
        x[0] = start_thread((uint32_t)x[0]);
        return 1;
    case 0x0A:  /* ExitThread: does not return */
        if (cur == &main_thread) {
            fprintf(stderr, "yw4: kernel: the main thread called ExitThread: not implemented\n");
            yw4_exit(3, __FILE__, __LINE__);
        }
        thread_exit(cur);
        host_unlock(&klock);
        longjmp(*exit_jump, 1);
    case 0x0B:  /* SleepThread(ns): 0 / -1 / -2 are yields */
        sleep_thread((int64_t)x[0]);
        return 1;
    case 0x0C: {  /* GetThreadPriority(_, handle) -> priority */
        KThread *t = thread_get((uint32_t)x[1]);
        x[0] = t ? R_OK : R_INVALID_HANDLE;
        x[1] = t ? (uint64_t)t->priority : 0;
        return 1;
    }
    case 0x0D: {  /* SetThreadPriority(handle, priority) */
        KThread *t = thread_get((uint32_t)x[0]);
        if (t) {
            t->priority = (int32_t)x[1];
            if (t->host) host_thread_set_priority(t->host, t->priority);
        }
        x[0] = t ? R_OK : R_INVALID_HANDLE;
        return 1;
    }
    case 0x0E: {  /* GetThreadCoreMask(_, _, handle) -> ideal core, affinity mask */
        KThread *t = thread_get((uint32_t)x[2]);
        x[0] = t ? R_OK : R_INVALID_HANDLE;
        x[1] = t ? (uint64_t)(uint32_t)t->core : 0;
        x[2] = 0x7;  /* cores 0-2: an application's */
        return 1;
    }
    case 0x0F: {  /* SetThreadCoreMask(handle, ideal core, mask): recorded, not enforced */
        KThread *t = thread_get((uint32_t)x[0]);
        if (t && (int32_t)x[1] >= 0) t->core = (int32_t)x[1];
        x[0] = t ? R_OK : R_INVALID_HANDLE;
        return 1;
    }
    case 0x10:  /* GetCurrentProcessorNumber: the ideal core, as threads don't migrate here */
        x[0] = (uint64_t)cur->core;
        return 1;
    case 0x25: {  /* GetThreadId(_, handle) -> id */
        KThread *t = thread_get((uint32_t)x[1]);
        x[0] = t ? R_OK : R_INVALID_HANDLE;
        x[1] = t ? t->id : 0;
        return 1;
    }
    default:
        return 0;
    }
}

/* Event, synchronisation, mutex, condvar and address-arbiter SVCs; returns 1 if handled. */
static int svc_sync(uint64_t *x, uint32_t imm) {
    switch (imm) {
    case 0x11: case 0x12: case 0x17: {  /* SignalEvent / ClearEvent / ResetSignal(handle) */
        KEvent *e = event_get((uint32_t)x[0]);
        if (!e) x[0] = R_INVALID_HANDLE;
        else if (imm == 0x11) yw4_event_signal(e), x[0] = R_OK;
        else if (imm == 0x17 && !e->signaled) x[0] = R_INVALID_STATE;
        else yw4_event_clear(e), x[0] = R_OK;
        return 1;
    }
    case 0x18: {  /* WaitSynchronization(_, handles, count, timeout ns) -> index */
        int32_t index = -1;
        x[0] = wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &index);
        x[1] = (uint64_t)(uint32_t)index;
        return 1;
    }
    case 0x19: {  /* CancelSynchronization(thread handle) */
        KThread *t = thread_get((uint32_t)x[0]);
        if (!t) { x[0] = R_INVALID_HANDLE; return 1; }
        if (t->wait == WAIT_SYNC) end_wait(t, R_CANCELLED);
        else t->cancel_pending = 1;
        x[0] = R_OK;
        return 1;
    }
    case 0x1A:  /* ArbitrateLock(owner handle, mutex, requester tag) */
        x[0] = arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]);
        return 1;
    case 0x1B:  /* ArbitrateUnlock(mutex) */
        if (x[0] & 3) { x[0] = R_INVALID_ADDRESS; return 1; }
        release_lock(x[0]);
        x[0] = R_OK;
        return 1;
    case 0x1C:  /* WaitProcessWideKeyAtomic(mutex, key, tag, timeout ns) */
        x[0] = wait_condvar(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]);
        return 1;
    case 0x1D:  /* SignalProcessWideKey(key, count; <= 0: all) */
        signal_condvar(x[0], (int32_t)x[1]);
        x[0] = R_OK;
        return 1;
    case 0x34:  /* WaitForAddress(address, type, value, timeout ns) */
        x[0] = wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]);
        return 1;
    case 0x35:  /* SignalToAddress(address, type, value, count; <= 0: all) */
        x[0] = signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]);
        return 1;
    case 0x45: {  /* CreateEvent -> writable, readable (one object behind both handles) */
        uint32_t w;
        KEvent *e = yw4_event_new(&w);
        x[0] = R_OK;
        x[1] = w;
        x[2] = yw4_handle_new(&e->obj);
        return 1;
    }
    default:
        return 0;
    }
}

/* Handle, system-tick, IPC, debug and GetInfo SVCs; returns 1 if handled (0x26 Break does not return). */
static int svc_ipc_misc(CPUState *ctx, uint32_t imm) {
    uint64_t *x = ctx->x;
    switch (imm) {
    case 0x16: {  /* CloseHandle(handle) */
        uint32_t h = (uint32_t)x[0];
        KThread *t = thread_get(h);
        if (!ipc_close_handle(h)) yw4_handle_close(h);
        if (t && h != PSEUDO_CURRENT_THREAD) {
            t->handle_closed = 1;
            thread_free_if_done(t);
        }
        x[0] = R_OK;
        return 1;
    }
    case 0x1E:  /* GetSystemTick */
        x[0] = yw4_cntpct();
        return 1;
    case 0x1F: {  /* ConnectToNamedPort(_, name) -> session */
        uint32_t h = 0;
        x[0] = ipc_connect_named_port((const char *)GPTR(x[1]), &h);
        x[1] = h;
        return 1;
    }
    case 0x21:  /* SendSyncRequest(session): the message is in this thread's TLR */
        x[0] = ipc_send_request((uint32_t)x[0], ctx->tpidrro_el0);
        return 1;
    case 0x22:  /* SendSyncRequestWithUserBuffer(buffer, size, session) */
        x[0] = ipc_send_request((uint32_t)x[2], x[0]);
        return 1;
    case 0x26: {  /* Break(reason, info, size): the program stops itself */
        char where[48];
        fprintf(stderr, "yw4: guest svcBreak(reason %#" PRIx64 ") at %s", x[0], yw4_describe(x[30], where));
        if (x[1] && x[2] == 4)
            fprintf(stderr, ", result %#x (module %u, description %u)", *u32p(x[1]), *u32p(x[1]) & 0x1FF, *u32p(x[1]) >> 9);
        fprintf(stderr, " on thread %" PRIu64 "\n", cur->id);
        backtrace(ctx);
        yw4_exit(3, __FILE__, __LINE__);
    }
    case 0x27:  /* OutputDebugString(text, size) */
        fprintf(stderr, "[game debug] %.*s\n", (int)x[1], (const char *)GPTR(x[0]));
        x[0] = R_OK;
        return 1;
    case 0x29: {  /* GetInfo(_, id0, handle, id1) -> value */
        uint64_t v = 0;
        x[0] = get_info((uint32_t)x[1], (uint32_t)x[2], x[3], &v);
        x[1] = v;
        return 1;
    }
    default:
        return 0;
    }
}

static void svc(CPUState *ctx, uint32_t imm) {
    uint64_t *x = ctx->x;
    if (svc_memory(x, imm) || svc_thread(x, imm) || svc_sync(x, imm) || svc_ipc_misc(ctx, imm))
        return;
    char where[48];
    fprintf(stderr, "yw4: unimplemented SVC %#x at %s on thread %" PRIu64 " (x0=%#" PRIx64 " x1=%#" PRIx64
                    " x2=%#" PRIx64 " x3=%#" PRIx64 ")\n", imm, yw4_describe(x[30], where), cur->id, x[0], x[1], x[2], x[3]);
    yw4_exit(3, __FILE__, __LINE__);
}

/* YW4_WAITPROF=1: where the main thread blocks (SleepThread, WaitSynchronization, ArbitrateLock,
 * WaitProcessWideKeyAtomic, WaitForAddress), per guest call stack: time and count, reported
 * with the performance summary every 600 frames. Only the main thread writes and reads the table. */
#define WAITPROF_SLOTS 256
#define WAITPROF_DEPTH 8
typedef struct {
    uint64_t stack[WAITPROF_DEPTH];
    int depth;
    uint32_t imm;
    uint64_t addr;   /* x0 at the call: the address (or mutex) waited on */
    uint64_t count;
    int64_t ns;
} WaitSite;
static WaitSite wait_sites[WAITPROF_SLOTS];
static int waitprof;
static int svc_trace;
static uint64_t waitprof_thread;  /* YW4_WAITPROF_THREAD=n: watch guest thread n instead of the main thread (0: main) */

static void waitprof_add(uint32_t imm, uint64_t addr, const uint64_t *st, int k, int64_t ns) {
    uint64_t h = imm ^ (addr * 0x9E3779B97F4A7C15ull);
    for (int i = 0; i < k; i++) h = (h ^ st[i]) * 0x100000001B3ull;
    for (uint64_t i = h % WAITPROF_SLOTS, n = 0; n < WAITPROF_SLOTS; i = (i + 1) % WAITPROF_SLOTS, n++) {
        WaitSite *w = &wait_sites[i];
        if (w->count && (w->imm != imm || w->addr != addr || w->depth != k || memcmp(w->stack, st, (size_t)k * 8)))
            continue;
        if (!w->count) memcpy(w->stack, st, (size_t)k * 8), w->depth = k, w->imm = imm, w->addr = addr;
        w->count++, w->ns += ns;
        return;
    }
}

/* The signal side (YW4_WAITPROF): SignalToAddress calls per signalling guest thread, address and stack.
 * Written under klock (in the svc), read under klock by the report. */
typedef struct {
    uint64_t stack[WAITPROF_DEPTH];
    int depth;
    uint64_t tid, addr, count;
} SignalSite;
static SignalSite signal_sites[WAITPROF_SLOTS];

static void signalprof_add(uint64_t tid, uint64_t addr, const uint64_t *st, int k) {
    uint64_t h = (tid * 0x100000001B3ull) ^ (addr * 0x9E3779B97F4A7C15ull);
    for (int i = 0; i < k; i++) h = (h ^ st[i]) * 0x100000001B3ull;
    for (uint64_t i = h % WAITPROF_SLOTS, n = 0; n < WAITPROF_SLOTS; i = (i + 1) % WAITPROF_SLOTS, n++) {
        SignalSite *s = &signal_sites[i];
        if (s->count && (s->tid != tid || s->addr != addr || s->depth != k || memcmp(s->stack, st, (size_t)k * 8)))
            continue;
        if (!s->count) memcpy(s->stack, st, (size_t)k * 8), s->depth = k, s->tid = tid, s->addr = addr;
        s->count++;
        return;
    }
}

/* YW4_HANDOFF_PROBE=<dispatch address>,<done address> (hex, with YW4_WAITPROF=1): times, per frame, the main thread's
 * wait on the done address, its dispatch signal to the dispatch address, and the done signal (from the thread that
 * finishes the job). The wait report prints the averages. Times in a ring under klock. */
enum { PROBE_WAIT0, PROBE_WAIT1, PROBE_DISPATCH, PROBE_DONE };
typedef struct { uint8_t kind; int64_t t; } ProbeEv;
#define PROBE_N 4096
static ProbeEv probe_ev[PROBE_N];
static uint32_t probe_n;
static uint64_t probe_dispatch, probe_done;
static int probe_on;

static void probe_rec(int kind, int64_t t) {  /* klock held */
    probe_ev[probe_n % PROBE_N] = (ProbeEv){(uint8_t)kind, t};
    probe_n++;
}

/* YW4_MUTEX_HOLD=1 (with YW4_WAITPROF=1): how long each guest mutex is held, from a successful ArbitrateLock to the
 * ArbitrateUnlock of the same mutex, per mutex and locking thread. Written under klock; reported with the wait report.
 * It replaces the ArbitrateLock/Unlock wait tally, which these calls go around. LIMITATION: uncontended lock and unlock
 * are done in guest code without a kernel call, so only contended locks are seen here; the hold times this prints are
 * not usable (they pair a lock with a later unlock that may be far apart). The wait tally of ArbitrateLock is the
 * measure that holds: each contended acquisition waits about 15-20 us (see the wait report). */
static int mutex_hold_on;
typedef struct { uint64_t addr, tid, count; int64_t ns; } HoldSite;
static HoldSite hold_sites[64];
typedef struct { uint64_t addr, tid; int64_t since; } HoldOpen;
static HoldOpen hold_open[32];

static void hold_acquire(uint64_t addr, uint64_t tid, int64_t t) {  /* klock held */
    for (int i = 0; i < 32; i++)
        if (!hold_open[i].addr) { hold_open[i] = (HoldOpen){addr, tid, t}; return; }
}

static void hold_release(uint64_t addr, int64_t t) {  /* klock held */
    for (int i = 0; i < 32; i++) {
        if (hold_open[i].addr != addr) continue;
        uint64_t tid = hold_open[i].tid;
        int64_t dur = t - hold_open[i].since;
        hold_open[i].addr = 0;
        for (int j = 0; j < 64; j++) {
            HoldSite *h = &hold_sites[j];
            if (h->count && h->addr == addr && h->tid == tid) { h->count++, h->ns += dur; return; }
            if (!h->count) { h->addr = addr, h->tid = tid, h->count = 1, h->ns = dur; return; }
        }
        return;
    }
}

/* YW4_WAKE_PROBE=1 (with YW4_WAITPROF=1): for each contended guest mutex (an ArbitrateLock that had to wait), how
 * long the waiter waited, and how long after the holder's ArbitrateUnlock it returned (the wake-up). Under klock. */
/* YW4_LOCK_SPIN=<ns>: a contended ArbitrateLock spins up to this long watching the mutex word (outside klock) before it
 * sleeps in the kernel; if the holder lets go in that time, the sleep and wake-up (a few us each) are skipped. 0: off. */
static int64_t lock_spin_ns;

static int wake_on;
typedef struct { uint64_t mutex, t; } WakeUnlock;
static WakeUnlock wake_unl[32];
typedef struct { uint64_t mutex, tid, count; int64_t wake_ns, wait_ns; int depth; uint64_t stack[WAITPROF_DEPTH]; } WakeStat;
static WakeStat wake_stats[64];

static void wake_unlocked(uint64_t mutex, int64_t t) {  /* klock held */
    for (int i = 0; i < 32; i++)
        if (wake_unl[i].mutex == mutex || !wake_unl[i].mutex) { wake_unl[i].mutex = mutex, wake_unl[i].t = t; return; }
    wake_unl[mutex % 32].mutex = mutex, wake_unl[mutex % 32].t = t;
}

static int wake_find(uint64_t mutex) {  /* klock held: index of the mutex's last unlock, or -1 */
    for (int i = 0; i < 32; i++)
        if (wake_unl[i].mutex == mutex) return i;
    return -1;
}

static void wake_stat(uint64_t mutex, uint64_t tid, int64_t wake, int64_t wait, const uint64_t *st, int k) {  /* klock held */
    for (int j = 0; j < 64; j++) {
        WakeStat *s = &wake_stats[j];
        if (s->count && s->mutex == mutex && s->tid == tid) { s->count++, s->wake_ns += wake, s->wait_ns += wait; return; }
        if (!s->count) {
            s->mutex = mutex, s->tid = tid, s->count = 1, s->wake_ns = wake, s->wait_ns = wait;
            s->depth = k, memcpy(s->stack, st, (size_t)k * 8);  /* the first call's guest stack */
            return;
        }
    }
}

void yw4_wait_report(FILE *f, int frames) {
    if (waitprof <= 0 || frames <= 0) return;
    static const char *const names[] = {[0x0B] = "SleepThread", [0x18] = "WaitSynchronization",
                                        [0x1A] = "ArbitrateLock", [0x1C] = "WaitProcessWideKey", [0x34] = "WaitForAddress"};
    host_lock(&klock);  /* the watched thread writes the table under klock too */
    int64_t total = 0;
    for (int i = 0; i < WAITPROF_SLOTS; i++) total += wait_sites[i].ns;
    if (waitprof_thread)
        fprintf(f, "  thread %" PRIu64 " waits, last %d frames: %.2f ms/frame\n", waitprof_thread, frames,
                (double)total / 1e6 / frames);
    else
        fprintf(f, "  main thread waits, last %d frames: %.2f ms/frame\n", frames, (double)total / 1e6 / frames);
    for (int shown = 0; shown < 8; shown++) {
        WaitSite *best = NULL;
        for (int i = 0; i < WAITPROF_SLOTS; i++)
            if (wait_sites[i].count && (!best || wait_sites[i].ns > best->ns)) best = &wait_sites[i];
        if (!best || best->ns * 100 < total) break;  /* under 1% of the waiting */
        char where[48];
        fprintf(f, "    %.2f ms/frame, %.1f calls/frame, %s at %#" PRIx64 ":", (double)best->ns / 1e6 / frames,
                (double)best->count / frames, names[best->imm], best->addr);
        for (int i = 0; i < best->depth; i++) fprintf(f, " %s", yw4_describe(best->stack[i] - 4, where));
        fprintf(f, "\n");
        best->count = 0, best->ns = 0;  /* taken out of the search; cleared below */
    }
    memset(wait_sites, 0, sizeof wait_sites);
    fprintf(f, "  SignalToAddress calls, last %d frames (signalling thread, address, call stack):\n", frames);
    for (int shown = 0; shown < 8; shown++) {
        SignalSite *best = NULL;
        for (int i = 0; i < WAITPROF_SLOTS; i++)
            if (signal_sites[i].count && (!best || signal_sites[i].count > best->count)) best = &signal_sites[i];
        if (!best) break;
        char where[48];
        fprintf(f, "    %.2f calls/frame, thread %" PRIu64 ", address %#" PRIx64 ":", (double)best->count / frames,
                best->tid, best->addr);
        for (int i = 0; i < best->depth; i++) fprintf(f, " %s", yw4_describe(best->stack[i] - 4, where));
        fprintf(f, "\n");
        best->count = 0;  /* taken out of the search; cleared below */
    }
    memset(signal_sites, 0, sizeof signal_sites);
    if (wake_on > 0) {
        fprintf(f, "  contended mutex waits, last %d frames (mutex, waiting thread): per frame, average wait, average wake after unlock\n", frames);
        for (int shown = 0; shown < 8; shown++) {
            WakeStat *best = NULL;
            for (int i = 0; i < 64; i++)
                if (wake_stats[i].count && (!best || wake_stats[i].wait_ns > best->wait_ns)) best = &wake_stats[i];
            if (!best) break;
            fprintf(f, "    %.2f per frame, mutex %#" PRIx64 ", thread %" PRIu64 ": waited %.1f us, woke %.1f us after the unlock\n",
                    (double)best->count / frames, best->mutex, best->tid, (double)best->wait_ns / best->count / 1e3,
                    (double)best->wake_ns / best->count / 1e3);
            char where[48];
            fprintf(f, "      from:");
            for (int i = 0; i < best->depth; i++) fprintf(f, " %s", yw4_describe(best->stack[i] - 4, where));
            fprintf(f, "\n");
            best->count = 0;
        }
        memset(wake_stats, 0, sizeof wake_stats);
        memset(wake_unl, 0, sizeof wake_unl);
    }
    if (mutex_hold_on > 0) {
        fprintf(f, "  mutex holds, last %d frames (mutex, locking thread: holds per frame, average hold):\n", frames);
        for (int shown = 0; shown < 8; shown++) {
            HoldSite *best = NULL;
            for (int i = 0; i < 64; i++)
                if (hold_sites[i].count && (!best || hold_sites[i].ns > best->ns)) best = &hold_sites[i];
            if (!best) break;
            fprintf(f, "    %.2f per frame, mutex %#" PRIx64 ", thread %" PRIu64 ": average %.3f ms, total %.2f ms a frame\n",
                    (double)best->count / frames, best->addr, best->tid, (double)best->ns / best->count / 1e6,
                    (double)best->ns / 1e6 / frames);
            best->count = 0;
        }
        memset(hold_sites, 0, sizeof hold_sites);
    }
    if (probe_on > 0) {  /* the hand-off probe: averages over the events since the last report */
        uint32_t n = probe_n < PROBE_N ? probe_n : PROBE_N, start = probe_n - n;
        double wait = 0, work = 0, t20 = 0, tail = 0;
        int nw = 0, nwork = 0, nt20 = 0, ntail = 0;
        int64_t w0 = -1, w1 = -1, disp = -1;
        int tail_done = 1, t20_done = 1, kinds[4] = {0, 0, 0, 0};
        for (uint32_t i = 0; i < n; i++) {
            ProbeEv e = probe_ev[(start + i) % PROBE_N];
            kinds[e.kind]++;
            switch (e.kind) {
            case PROBE_WAIT0:  /* a main-thread wait starts; the dispatch-to-this-wait gap counts once per cycle */
                if (disp >= 0 && !tail_done) tail += (double)(e.t - disp), ntail++, tail_done = 1;
                w0 = e.t;
                break;
            case PROBE_WAIT1:
                if (w0 >= 0) wait += (double)(e.t - w0), nw++;
                w1 = e.t;
                break;
            case PROBE_DISPATCH:
                if (w1 >= 0) work += (double)(e.t - w1), nwork++;
                disp = e.t, w1 = -1, tail_done = 0, t20_done = 0;
                break;
            case PROBE_DONE:  /* the job's done signal, from the worker thread */
                if (disp >= 0 && !t20_done) t20 += (double)(e.t - disp), nt20++, t20_done = 1;
                break;
            }
        }
        fprintf(f, "  hand-off probe events: wait start %d, wait end %d, dispatch %d, done %d\n",
                kinds[PROBE_WAIT0], kinds[PROBE_WAIT1], kinds[PROBE_DISPATCH], kinds[PROBE_DONE]);
        fprintf(f, "  hand-off probe, last %d frames: main waits %.2f ms (%d), main work before dispatch %.2f ms (%d),"
                   " dispatch to done %.2f ms (%d), dispatch to next wait %.2f ms (%d)\n", frames,
                nw ? wait / nw / 1e6 : 0.0, nw, nwork ? work / nwork / 1e6 : 0.0, nwork,
                nt20 ? t20 / nt20 / 1e6 : 0.0, nt20, ntail ? tail / ntail / 1e6 : 0.0, ntail);
        probe_n = 0;
    }
    host_unlock(&klock);
}

/* Reads the profiling switches once, from yw4_kernel_init before any guest thread runs:
 * the SVC path then only reads them. */
static void svc_env_init(void) {
    const char *t = getenv("YW4_TRACE_SVC");
    svc_trace = t && *t && *t != '0';
    t = getenv("YW4_WAITPROF");
    waitprof = t && *t && *t != '0';
    t = getenv("YW4_WAITPROF_THREAD");
    waitprof_thread = t ? strtoull(t, NULL, 10) : 0;
    t = getenv("YW4_LOCK_SPIN");
    lock_spin_ns = t ? atoll(t) : 0;
    t = getenv("YW4_WAKE_PROBE");
    wake_on = t && *t != '0';  /* as before: set and not empty-or-0 */
    t = getenv("YW4_MUTEX_HOLD");
    mutex_hold_on = t && *t && *t != '0';
    t = getenv("YW4_HANDOFF_PROBE");  /* <dispatch>,<done> */
    char *e = NULL;
    probe_dispatch = t ? strtoull(t, &e, 0) : 0;
    probe_done = e && *e == ',' ? strtoull(e + 1, NULL, 0) : 0;
    probe_on = probe_dispatch && probe_done;
}

void yw4_svc(CPUState *ctx, uint32_t imm) {
    const int trace = svc_trace;
    if (lock_spin_ns > 0 && imm == 0x1A) {
        uint32_t *m = u32p(ctx->x[1]);
        uint32_t seen = __atomic_load_n(m, __ATOMIC_ACQUIRE);
        int64_t until = host_now_ns() + lock_spin_ns;
        while (__atomic_load_n(m, __ATOMIC_ACQUIRE) == seen && host_now_ns() < until) { }
    }
    if (wake_on && (imm == 0x1A || imm == 0x1B)) {
        host_lock(&klock);
        if (imm == 0x1B) {
            wake_unlocked(ctx->x[0], host_now_ns());
            svc(ctx, imm);
        } else {
            uint64_t mutex = ctx->x[1], tid = cur ? cur->id : 0, st[WAITPROF_DEPTH];
            int k = yw4_call_stack(ctx, st, WAITPROF_DEPTH);
            int64_t t0 = host_now_ns();
            svc(ctx, imm);
            int64_t t1 = host_now_ns();
            int i = ctx->x[0] == R_OK ? wake_find(mutex) : -1;
            if (i >= 0) {
                int64_t wake = t1 - wake_unl[i].t;
                wake_unl[i].mutex = 0;  /* consumed: one wake per unlock */
                if (t1 - t0 > 2000 && wake < 5000000) wake_stat(mutex, tid, wake, t1 - t0, st, k);
            }
        }
        host_unlock(&klock);
        return;
    }
    if (mutex_hold_on && (imm == 0x1A || imm == 0x1B)) {
        host_lock(&klock);
        uint64_t mutex = imm == 0x1A ? ctx->x[1] : ctx->x[0], tid = cur ? cur->id : 0;
        svc(ctx, imm);
        int64_t t = host_now_ns();
        if (imm == 0x1A && ctx->x[0] == R_OK) hold_acquire(mutex, tid, t);
        if (imm == 0x1B) hold_release(mutex, t);
        host_unlock(&klock);
        return;
    }
    if (probe_on && imm == 0x34 && cur == &main_thread && ctx->x[0] == probe_done) {
        host_lock(&klock);
        probe_rec(PROBE_WAIT0, host_now_ns());
        svc(ctx, imm);
        probe_rec(PROBE_WAIT1, host_now_ns());
        host_unlock(&klock);
        return;
    }
    if (probe_on && imm == 0x35 && ((ctx->x[0] == probe_dispatch && cur == &main_thread) || ctx->x[0] == probe_done)) {
        int done = ctx->x[0] == probe_done;
        host_lock(&klock);
        svc(ctx, imm);
        probe_rec(done ? PROBE_DONE : PROBE_DISPATCH, host_now_ns());
        host_unlock(&klock);
        return;
    }
    if (waitprof && (waitprof_thread ? cur->id == waitprof_thread : cur == &main_thread) &&
        (imm == 0x0B || imm == 0x18 || imm == 0x1A || imm == 0x1C || imm == 0x34)) {
        uint64_t st[WAITPROF_DEPTH];
        int k = yw4_call_stack(ctx, st, WAITPROF_DEPTH);
        uint64_t addr = ctx->x[0];
        if (imm == 0x1A) {  /* ArbitrateLock: x0 is the owner's handle; tally the owner's thread id (bit 40 marks it) */
            host_lock(&klock);
            KThread *ot = thread_get((uint32_t)ctx->x[0]);
            if (ot) addr = ((uint64_t)ot->id) | (1ull << 40);  /* read under klock: another thread may free ot */
            host_unlock(&klock);
        }
        int64_t t0 = host_now_ns();
        host_lock(&klock);
        svc(ctx, imm);
        waitprof_add(imm, addr, st, k, host_now_ns() - t0);
        host_unlock(&klock);
        return;
    }
    if (waitprof && imm == 0x35) {  /* SignalToAddress: who signals the address the waits above are on */
        uint64_t st[WAITPROF_DEPTH];
        int k = yw4_call_stack(ctx, st, WAITPROF_DEPTH);
        uint64_t addr = ctx->x[0], tid = cur ? cur->id : 0;
        host_lock(&klock);
        svc(ctx, imm);
        signalprof_add(tid, addr, st, k);
        host_unlock(&klock);
        return;
    }
    uint64_t in[4] = {ctx->x[0], ctx->x[1], ctx->x[2], ctx->x[3]};
    host_lock(&klock);
    svc(ctx, imm);
    if (trace)
        fprintf(stderr, "yw4: [t%" PRIu64 "] svc %#04x(%#" PRIx64 ", %#" PRIx64 ", %#" PRIx64 ", %#" PRIx64 ") -> %#" PRIx64
                        " %#" PRIx64 "\n", cur->id, imm, in[0], in[1], in[2], in[3], ctx->x[0], ctx->x[1]);
    host_unlock(&klock);
}

extern uint64_t yw4_frames_presented;  /* dispatch.c */

extern int yw4_replay_done;  /* svc_hid.c */

/* Replays that don't drift: while a replay (YW4_REPLAY) gives the input, the thread that presents (the game's main
 * loop) reads a counter that moves exactly 1/60 s per presented frame, so the game's time step (nnMain measures it
 * with this counter) is a fixed 1/60; plus one count per read so a wait on it can't stand still. Other threads keep
 * real time. svc_hid.c plays the replay by presented frame (vi.c). A slow loading screen or shader build then no
 * longer shifts what happens after it: the town walk ended in the same place 3 runs of 3 (2026-10-31), against 3
 * different places on the wall clock. The game's time then follows its frames, not the wall: right for tests, not
 * for timing. When the replay hands over (its last line), real time again, never going back.
 * YW4_REPLAY_CLOCK=real: the replay on the wall clock as before.
 * YW4_FRAME_CLOCK=1 (recording a route: tools.dev.run --record): the frame clock from the start and for good, live
 * play too, so the recording is stepped exactly as its replay will be. Live play on the wall clock stepped the game by
 * each frame's real time while the replay steps it by 1/60: a recorded bike ride ended somewhere else (2026-11-30). */
int yw4_frame_clock_kept(void) {
    static int keep = -1;
    if (keep < 0) keep = getenv("YW4_FRAME_CLOCK") && atoi(getenv("YW4_FRAME_CLOCK")) > 0;
    return keep;
}

int yw4_replay_frame_clock(void) {
    static int on = -1;
    if (on < 0) on = getenv("YW4_REPLAY") && !(getenv("YW4_REPLAY_CLOCK") && !strcmp(getenv("YW4_REPLAY_CLOCK"), "real"));
    if (yw4_frame_clock_kept()) return 1;
    /* from the start (the boot logos too, or the title comes up on a different frame each run) to the hand-over */
    return on && !__atomic_load_n(&yw4_replay_done, __ATOMIC_ACQUIRE);
}

static uint64_t real_cntpct(void);

/* CNTPCT_EL0 counts at 19.2 MHz from boot on the Switch: here, from the first call. */
uint64_t yw4_cntpct(void) {
    if (!cur || !(cur->roles & YW4_ROLE_PRESENT)) return real_cntpct();
    static uint64_t base, last, offset;  /* the main loop's thread only */
    if (yw4_replay_frame_clock()) {
        /* YW4_REPLAY_HZ=<rate> (tests): from presented frame YW4_REPLAY_HZ_AT on, each frame moves 1/rate s instead
         * of 1/60, so the game's logic steps as at that frame rate (issue #9: a running jump at 30 vs 120 fps) */
        static uint64_t step_hz, hz_at, acc, acc_frame;
        static int hz_read;
        if (!hz_read) {
            const char *e = getenv("YW4_REPLAY_HZ"), *a = getenv("YW4_REPLAY_HZ_AT");
            step_hz = e && atoi(e) > 0 ? 19200000u / (uint64_t)atoi(e) : 320000u;
            hz_at = a ? strtoull(a, NULL, 10) : 0;
            hz_read = 1;
        }
        uint64_t f = __atomic_load_n(&yw4_frames_presented, __ATOMIC_RELAXED);
        if (!base) base = real_cntpct(), acc_frame = f;
        for (; acc_frame < f; acc_frame++) acc += acc_frame >= hz_at ? step_hz : 320000u;  /* 19.2 MHz / 60 */
        uint64_t v = base + acc;
        last = v > last ? v : last + 1;
        return last;
    }
    uint64_t r = real_cntpct();
    if (r + offset <= last) offset = last + 1 - r;  /* after a frame-clock replay: real time on from where it was */
    return last = r + offset;
}

static uint64_t real_cntpct(void) {
    static int64_t start;
    int64_t now = host_now_ns();
    int64_t s = __atomic_load_n(&start, __ATOMIC_RELAXED);
    if (!s) {
        int64_t zero = 0;
        __atomic_compare_exchange_n(&start, &zero, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        s = __atomic_load_n(&start, __ATOMIC_RELAXED);
    }
    return (uint64_t)((unsigned __int128)(now - s) * 192u / 10000u);
}

void yw4_msr_fpcr(CPUState *ctx, uint64_t value) {
    if (value != 0) {  /* rounding modes, flush-to-zero, default NaN: not modelled (decision 0008) */
        fprintf(stderr, "yw4: guest sets FPCR to %#" PRIx64 "; only 0 is supported\n", value);
        yw4_exit(3, __FILE__, __LINE__);
    }
    ctx->fpcr = 0;
}
