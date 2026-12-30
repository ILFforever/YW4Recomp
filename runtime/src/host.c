/* Host threads, locks, condition variables and a monotonic clock (host.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host.h"

_Thread_local HostCrumb host_crumbs[16];
_Thread_local unsigned host_crumb_n;

void host_crumbs_print(void) {
    unsigned n = host_crumb_n;
    if (!n) fprintf(stderr, "yw4: crash steps: none recorded on this thread\n");
    for (unsigned i = 0; i < 16 && i < n; i++) {
        const HostCrumb *c = &host_crumbs[(n - 1 - i) & 15];
        fprintf(stderr, "yw4: crash step -%u: %s %#llx %#llx\n", i, c->what ? c->what : "?", (unsigned long long)c->a,
                (unsigned long long)c->b);
    }
}

#ifndef _WIN32
#include <dlfcn.h>
#include <signal.h>
#include <sys/resource.h>  /* getrusage(RUSAGE_THREAD): host_thread_usage */
#include <ucontext.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

void yw4_exit(int code, const char *file, int line) {
    const char *base = strrchr(file, '/');
    const char *b2 = strrchr(file, '\\');
    if (b2 && (!base || b2 > base)) base = b2;
    base = base ? base + 1 : file;
#ifdef _WIN32
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    if (GlobalMemoryStatusEx(&m))
        fprintf(stderr, "yw4: exit %d from %s:%d (memory: %llu MiB of %llu free, commit %llu MiB of %llu free)\n", code,
                base, line, (unsigned long long)(m.ullAvailPhys >> 20), (unsigned long long)(m.ullTotalPhys >> 20),
                (unsigned long long)(m.ullAvailPageFile >> 20), (unsigned long long)(m.ullTotalPageFile >> 20));
    else
#endif
        fprintf(stderr, "yw4: exit %d from %s:%d\n", code, base, line);
    exit(code);
}

#ifdef _WIN32
#include <io.h>  /* _commit */
#else
#include <unistd.h>  /* fsync */
#endif

int host_file_sync(FILE *f) {
    if (fflush(f)) return -1;
#ifdef _WIN32
    return _commit(_fileno(f));
#else
    return fsync(fileno(f));
#endif
}

int host_thread_usage(HostThreadUsage *u) {
    *u = (HostThreadUsage){0, 0, -1, -1, -1, -1};
#ifdef _WIN32
    FILETIME c, e, k, us;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &us)) return -1;
    u->sys_ns = (int64_t)(((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) * 100);
    u->user_ns = (int64_t)(((uint64_t)us.dwHighDateTime << 32 | us.dwLowDateTime) * 100);
    return 0;
#elif defined(RUSAGE_THREAD)
    struct rusage r;
    if (getrusage(RUSAGE_THREAD, &r)) return -1;
    u->user_ns = (int64_t)r.ru_utime.tv_sec * 1000000000 + (int64_t)r.ru_utime.tv_usec * 1000;
    u->sys_ns = (int64_t)r.ru_stime.tv_sec * 1000000000 + (int64_t)r.ru_stime.tv_usec * 1000;
    u->minflt = r.ru_minflt, u->majflt = r.ru_majflt, u->nvcsw = r.ru_nvcsw, u->nivcsw = r.ru_nivcsw;
    return 0;
#else
    return -1;
#endif
}

int host_replace_file(const char *tmp, const char *path) {
#ifdef _WIN32
    /* the A form: names in the process's code page, as fopen reads them (UTF-8 with yw4.manifest) */
    return MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
#else
    return rename(tmp, path);
#endif
}

#ifdef _WIN32
int host_wide_path(const char *path, wchar_t *out, int n) {
    return MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, path, -1, out, n) > 0 ? 0 : -1;
}
#endif

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#include <timeapi.h>
#include <psapi.h>

void host_lock_init(HostLock *l) { InitializeSRWLock((PSRWLOCK)l); }
void host_lock(HostLock *l) { AcquireSRWLockExclusive((PSRWLOCK)l); }
int host_trylock(HostLock *l) { return TryAcquireSRWLockExclusive((PSRWLOCK)l) != 0; }
void host_unlock(HostLock *l) { ReleaseSRWLockExclusive((PSRWLOCK)l); }

void host_cond_init(HostCond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
void host_cond_signal(HostCond *c) { WakeConditionVariable((PCONDITION_VARIABLE)c); }
void host_cond_broadcast(HostCond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }
void host_cond_destroy(HostCond *c) { (void)c; }  /* a CONDITION_VARIABLE holds no resources */

void host_cond_wait(HostCond *c, HostLock *l, int64_t timeout_ns) {
    /* Millisecond resolution, rounded up so a wait is never shorter than asked. */
    DWORD ms = INFINITE;
    if (timeout_ns >= 0) ms = timeout_ns >= 0xFFFFFFFEll * 1000000 ? 0xFFFFFFFE : (DWORD)((timeout_ns + 999999) / 1000000);
    SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)l, ms, 0);
}

typedef struct {
    void (*fn)(void *);
    void *arg;
} Start;

static unsigned __stdcall thread_entry(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

int host_thread_start(void (*fn)(void *), void *arg, size_t stack_size) {
    Start *s = malloc(sizeof *s);
    if (!s) return -1;
    s->fn = fn, s->arg = arg;
    uintptr_t h = _beginthreadex(NULL, (unsigned)stack_size, thread_entry, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) {
        free(s);
        return -1;
    }
    CloseHandle((HANDLE)h);  /* detached: nobody joins guest threads */
    return 0;
}

void host_yield(void) { SwitchToThread(); }

static void (*crash_report)(const char *, uint64_t, uint64_t);

/* module+offset of an address (the DLL that holds it: a driver's, not always yw4.exe) */
static void win_crash_frame(const char *tag, uintptr_t a) {
    HMODULE m = NULL;
    wchar_t wn[MAX_PATH] = L"?";
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)a, &m) || !m) {
        fprintf(stderr, "yw4: crash %s: %#llx (no module)\n", tag, (unsigned long long)a);
        return;
    }
    GetModuleFileNameW(m, wn, MAX_PATH);
    const wchar_t *base = wcsrchr(wn, L'\\');
    base = base ? base + 1 : wn;
    fprintf(stderr, "yw4: crash %s: %ls+%#llx\n", tag, base, (unsigned long long)(a - (uintptr_t)m));
}

/* The call chain (unwound from the faulting context), the registers, the loaded driver modules and the build. */
static void win_crash_details(CONTEXT *c) {
    fprintf(stderr, "yw4: crash thread %lu\n", (unsigned long)GetCurrentThreadId());
#if defined(_M_X64) || defined(__x86_64__)
    CONTEXT ctx = *c;
    if (!ctx.Rip && ctx.Rsp) {  /* a call through a null pointer: the caller's return address is on top of the stack */
        ctx.Rip = *(DWORD64 *)ctx.Rsp;
        ctx.Rsp += 8;
    }
    for (int i = 0; i < 48 && ctx.Rip; i++) {
        win_crash_frame("frame", (uintptr_t)ctx.Rip);
        DWORD64 base = 0;
        RUNTIME_FUNCTION *rf = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
        if (!rf) {  /* a leaf (or a call through a null pointer): the return address is on top of the stack */
            if (!ctx.Rsp) break;
            ctx.Rip = *(DWORD64 *)ctx.Rsp;
            ctx.Rsp += 8;
        } else {
            void *handler_data;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &handler_data, &frame, NULL);
        }
    }
    fprintf(stderr, "yw4: crash regs: rip %#llx rsp %#llx rbp %#llx rax %#llx rbx %#llx rcx %#llx rdx %#llx rsi %#llx rdi %#llx\n",
            (unsigned long long)c->Rip, (unsigned long long)c->Rsp, (unsigned long long)c->Rbp, (unsigned long long)c->Rax,
            (unsigned long long)c->Rbx, (unsigned long long)c->Rcx, (unsigned long long)c->Rdx, (unsigned long long)c->Rsi,
            (unsigned long long)c->Rdi);
    fprintf(stderr, "yw4: crash regs: r8 %#llx r9 %#llx r10 %#llx r11 %#llx r12 %#llx r13 %#llx r14 %#llx r15 %#llx\n",
            (unsigned long long)c->R8, (unsigned long long)c->R9, (unsigned long long)c->R10, (unsigned long long)c->R11,
            (unsigned long long)c->R12, (unsigned long long)c->R13, (unsigned long long)c->R14, (unsigned long long)c->R15);
#endif
    HMODULE mods[512];
    DWORD need = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) {
        for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 512; i++) {
            wchar_t wn[MAX_PATH];
            MODULEINFO mi;
            if (!GetModuleFileNameW(mods[i], wn, MAX_PATH) || !GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi))
                continue;
            wchar_t low[MAX_PATH];
            size_t n = wcslen(wn);
            for (size_t k = 0; k <= n; k++) low[k] = (wchar_t)towlower(wn[k]);
            if (wcsstr(low, L"vulkan") || wcsstr(low, L"amd") || wcsstr(low, L"nv") || wcsstr(low, L"ig") || wcsstr(low, L"yw4") ||
                wcsstr(low, L"streamline") || wcsstr(low, L"overlay") || wcsstr(low, L"obs") || wcsstr(low, L"reshade"))
                fprintf(stderr, "yw4: crash module: %#llx-%#llx %ls\n", (unsigned long long)(uintptr_t)mi.lpBaseOfDll,
                        (unsigned long long)((uintptr_t)mi.lpBaseOfDll + mi.SizeOfImage), wn);
        }
    }
}

static LONG WINAPI crash_filter(EXCEPTION_POINTERS *e) {
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    const char *what = r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ? "access violation"
                     : r->ExceptionCode == EXCEPTION_STACK_OVERFLOW ? "host stack overflow"
                     : r->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION ? "illegal instruction"
                     : "exception";
    win_crash_frame("in", (uintptr_t)r->ExceptionAddress);
    win_crash_details(e->ContextRecord);
    host_crumbs_print();
    crash_report(what, (uint64_t)(uintptr_t)r->ExceptionAddress,
                 r->NumberParameters >= 2 ? (uint64_t)r->ExceptionInformation[1] : 0);
    return EXCEPTION_CONTINUE_SEARCH;
}

void host_install_crash_handler(void (*report)(const char *, uint64_t, uint64_t)) {
    crash_report = report;
    SetUnhandledExceptionFilter(crash_filter);
}

/* Windows' default timer ticks every 15.6 ms: Sleep and timed condition-variable waits
 * round up to it, so a 16.7 ms vsync sleep really lasted ~31 ms. timeBeginPeriod(1) makes
 * it 1 ms for the whole process (and its waits). */
void host_timer_init(void) { timeBeginPeriod(1); }

/* A high-resolution waitable timer per thread (Windows 10 1803+: sub-millisecond), else Sleep. */
void host_sleep_ns(int64_t ns) {
    static _Thread_local HANDLE timer;
    static _Thread_local int tried;
    if (ns <= 0) return;
    /* The timer can't wait less than ~0.5 ms, but the game polls its job counters with
     * nn::os::SleepThread(1 us) on the main thread: each poll overslept ~500x. Short sleeps
     * give the core away and check the clock instead (YW4_SHORT_SLEEP=0: the timer, as before). */
    static int short_sleep = -1;
    if (short_sleep < 0) {
        const char *e = getenv("YW4_SHORT_SLEEP");
        short_sleep = !(e && *e == '0');
    }
    if (short_sleep && ns < 200000) {
        int64_t end = host_now_ns() + ns;
        do SwitchToThread();
        while (host_now_ns() < end);
        return;
    }
    if (!tried) {
        tried = 1;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    LARGE_INTEGER due;
    due.QuadPart = -(ns + 99) / 100;  /* relative, in 100 ns units */
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
    else Sleep((DWORD)((ns + 999999) / 1000000));
}

int64_t host_now_ns(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (int64_t)((unsigned __int128)now.QuadPart * 1000000000u / (uint64_t)freq.QuadPart);
}

int64_t host_process_age_ns(void) {
    FILETIME created, exited, kernel, user, now;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    GetSystemTimePreciseAsFileTime(&now);
    return (int64_t)((((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) -
                      ((uint64_t)created.dwHighDateTime << 32 | created.dwLowDateTime)) * 100);  /* 100 ns units */
}

void *host_thread_self(void) {
    HANDLE h = NULL;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                    THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_INFORMATION, FALSE, 0);
    return h;
}

void host_thread_release(void *thread) {
    if (thread) CloseHandle((HANDLE)thread);
}

void host_thread_set_priority(void *thread, int guest_priority) {
    static int on = -1;  /* YW4_THREAD_PRIO=0: every thread stays at normal priority (tests, A/B) */
    if (on < 0) on = !(getenv("YW4_THREAD_PRIO") && getenv("YW4_THREAD_PRIO")[0] == '0');
    if (!on) return;
    HANDLE h = thread ? (HANDLE)thread : GetCurrentThread();
    int p = THREAD_PRIORITY_NORMAL;
    if (guest_priority < 38) p = THREAD_PRIORITY_HIGHEST;
    else if (guest_priority <= 40) p = THREAD_PRIORITY_ABOVE_NORMAL;
    else if (guest_priority >= 58) p = THREAD_PRIORITY_LOWEST;
    else if (guest_priority >= 50) p = THREAD_PRIORITY_BELOW_NORMAL;
    SetThreadPriority(h, p);
}

int64_t host_thread_cpu_ns(void *thread) {
    FILETIME created, exited, kernel, user;
    if (!thread || !GetThreadTimes((HANDLE)thread, &created, &exited, &kernel, &user)) return 0;
    return (int64_t)((((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                      ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) * 100);
}

void host_process_usage(int64_t *cpu_ns, uint64_t *rss_bytes) {
    FILETIME created, exited, kernel, user;
    PROCESS_MEMORY_COUNTERS pmc = {sizeof pmc};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    *cpu_ns = (int64_t)((((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                         ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) * 100);  /* 100 ns units */
    *rss_bytes = GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc) ? pmc.WorkingSetSize : 0;
}

int host_cpu_count(void) {
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (int)n : 1;
}

void *host_reserve_watched(uint64_t want, size_t size) {
    void *p = VirtualAlloc((void *)(uintptr_t)want, size, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_NOACCESS);
    if (!p) {
        DWORD err = GetLastError();
        fprintf(stderr,
                "yw4: host_reserve_watched: VirtualAlloc at %#" PRIx64 " (%" PRIu64 " bytes) failed: error %lu\n",
                want, (uint64_t)size, (unsigned long)err);
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((void *)(uintptr_t)want, &mbi, sizeof mbi)) {
            char mod[MAX_PATH] = "";
            if (mbi.Type == MEM_IMAGE && mbi.AllocationBase) {
                GetModuleFileNameA((HMODULE)mbi.AllocationBase, mod, sizeof mod);
            }
            fprintf(stderr,
                    "yw4:   collision at %#" PRIx64 ": base=%#" PRIx64 " size=%#" PRIx64 " state=%#x type=%#x%s%s\n",
                    want, (uint64_t)(uintptr_t)mbi.BaseAddress, (uint64_t)mbi.RegionSize,
                    (unsigned)mbi.State, (unsigned)mbi.Type, mod[0] ? " module=" : "", mod[0] ? mod : "");
        }
    }
    return p;
}

void host_respawn(int argc, char **argv) {
    (void)argc;
    (void)argv;
    SetEnvironmentVariableA("YW4_ASLR_RETRY", "1");
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi = {0};
    char *cmd = _strdup(GetCommandLineA());
    /* The copy goes in a job that is killed when this process's handle to it closes, so stopping this process (a
     * test run's time limit, a launcher closing it) stops the copy too. Without it the copy ran on: a timed bench run
     * that respawned (2026-11-18) left a game open, and every later run refused to start. */
    HANDLE job = CreateJobObjectA(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    }
    if (cmd && CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        if (job) AssignProcessToJobObject(job, pi.hProcess);  /* before it runs: nothing it starts escapes */
        ResumeThread(pi.hThread);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        free(cmd);
        yw4_exit((int)code, __FILE__, __LINE__);
    }
    free(cmd);
}

/* Write watchpoint: the watched page is made read-only; a write to it faults on the writing
 * thread, which reports it (if it touches [addr, addr + size)), then the page is opened for
 * one single-stepped instruction and protected again. Writes to the page by other threads
 * during that one step are missed. */
static uint64_t ww_addr, ww_size, ww_page;
static void (*ww_report)(uint64_t pc, uint64_t addr);
static _Thread_local int ww_stepping, ww_hit;

static LONG CALLBACK ww_handler(EXCEPTION_POINTERS *e) {
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    DWORD old;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[0] == 1) {
        uint64_t a = (uint64_t)r->ExceptionInformation[1];
        if (a < ww_page || a >= ww_page + 4096) return EXCEPTION_CONTINUE_SEARCH;
        ww_hit = a < ww_addr + ww_size && a + 16 > ww_addr;
        if (ww_hit) ww_report((uint64_t)(uintptr_t)r->ExceptionAddress, a);
        VirtualProtect((void *)(uintptr_t)ww_page, 4096, PAGE_READWRITE, &old);
        e->ContextRecord->EFlags |= 0x100;  /* trap after this one instruction */
        ww_stepping = 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode == EXCEPTION_SINGLE_STEP && ww_stepping) {
        ww_stepping = 0;
        if (ww_hit) {  /* the watched bytes after the write */
            uint64_t v = 0;
            memcpy(&v, (const void *)(uintptr_t)ww_addr, ww_size < 8 ? ww_size : 8);
            fprintf(stderr, "       -> watched value now %#llx\n", (unsigned long long)v);
        }
        VirtualProtect((void *)(uintptr_t)ww_page, 4096, PAGE_READONLY, &old);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int host_write_watch(uint64_t addr, uint64_t size, void (*report)(uint64_t pc, uint64_t addr)) {
    DWORD old;
    ww_addr = addr, ww_size = size, ww_page = addr & ~(uint64_t)4095, ww_report = report;
    if (!AddVectoredExceptionHandler(1, ww_handler)) return -1;
    return VirtualProtect((void *)(uintptr_t)ww_page, 4096, PAGE_READONLY, &old) ? 0 : -1;
}

/* Read watchpoint (YW4_TRACE_AI, ai_trace.c): the page is made inaccessible; an access by the game reports it when it
 * touches [addr, addr + size) (any access in the page faults; only those are reported), then the page is opened for one
 * single-stepped instruction and closed again. After `left` reports it stays open. */
static uint64_t rw_addr, rw_size, rw_page;
static long rw_left;
static void (*rw_report)(uint64_t pc, uint64_t addr);
static _Thread_local int rw_stepping;

static LONG CALLBACK rw_handler(EXCEPTION_POINTERS *e) {
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    DWORD old;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && rw_page) {
        uint64_t a = (uint64_t)r->ExceptionInformation[1];
        if (a < rw_page || a >= rw_page + 4096) return EXCEPTION_CONTINUE_SEARCH;
        if (a < rw_addr + rw_size && a + 16 > rw_addr && __atomic_fetch_sub(&rw_left, 1, __ATOMIC_RELAXED) > 0)
            rw_report((uint64_t)(uintptr_t)r->ExceptionAddress, a);
        VirtualProtect((void *)(uintptr_t)rw_page, 4096, PAGE_READWRITE, &old);
        if (__atomic_load_n(&rw_left, __ATOMIC_RELAXED) <= 0) {  /* done: the page stays open */
            rw_page = 0;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        e->ContextRecord->EFlags |= 0x100;
        rw_stepping = 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode == EXCEPTION_SINGLE_STEP && rw_stepping) {
        rw_stepping = 0;
        if (rw_page) VirtualProtect((void *)(uintptr_t)rw_page, 4096, PAGE_NOACCESS, &old);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int host_read_watch(uint64_t addr, uint64_t size, long reports, void (*report)(uint64_t pc, uint64_t addr)) {
    static int added;
    DWORD old;
    rw_addr = addr, rw_size = size, rw_left = reports, rw_report = report, rw_page = addr & ~(uint64_t)4095;
    if (!added && !AddVectoredExceptionHandler(1, rw_handler)) return -1;
    added = 1;
    return VirtualProtect((void *)(uintptr_t)rw_page, 4096, PAGE_NOACCESS, &old) ? 0 : -1;
}

/* Calls of host_readable and their callers (profile.c reports them for a long frame, 2026-11-12) */
volatile long host_readable_calls;
volatile long long host_readable_ns, host_readable_max_ns;
volatile uintptr_t host_readable_callers[8];
volatile long host_readable_caller_n[8];

__attribute__((noinline)) int host_readable(uint64_t addr, uint64_t size) {
    __atomic_add_fetch(&host_readable_calls, 1, __ATOMIC_RELAXED);
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    for (int i = 0; i < 8; i++) {
        uintptr_t c = host_readable_callers[i];
        if (c == ra) { __atomic_add_fetch(&host_readable_caller_n[i], 1, __ATOMIC_RELAXED); break; }
        if (!c && __atomic_compare_exchange_n(&host_readable_callers[i], &c, ra, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            __atomic_add_fetch(&host_readable_caller_n[i], 1, __ATOMIC_RELAXED);
            break;
        }
    }
    MEMORY_BASIC_INFORMATION mbi;
    int64_t t0 = host_now_ns();
    SIZE_T got = VirtualQuery((void *)(uintptr_t)addr, &mbi, sizeof mbi);
    long long dt = host_now_ns() - t0;
    __atomic_add_fetch(&host_readable_ns, dt, __ATOMIC_RELAXED);
    if (dt > host_readable_max_ns) host_readable_max_ns = dt;
    if (!got || mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD)) return 0;
    if (!(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) return 0;
    if (addr + size < addr) return 0;
    return addr + size <= (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

long host_written_pages(uint64_t addr, uint64_t size, void (*fn)(uint64_t page, void *arg), void *arg) {
    enum { BATCH = 4096 };
    static void *pages[BATCH];  /* callers hold the draw path's lock */
    long total = 0;
    for (;;) {
        ULONG_PTR n = BATCH;
        DWORD gran;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, (void *)(uintptr_t)addr, (SIZE_T)size, pages, &n, &gran)) return -1;
        for (ULONG_PTR i = 0; i < n; i++) fn((uint64_t)(uintptr_t)pages[i], arg);
        total += (long)n;
        if (n < BATCH) return total;  /* a full batch: there may be more */
    }
}

#else
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include <sched.h>
#include <signal.h>

void host_lock_init(HostLock *l) { pthread_mutex_init(l, NULL); }
void host_lock(HostLock *l) { pthread_mutex_lock(l); }
int host_trylock(HostLock *l) { return pthread_mutex_trylock(l) == 0; }
void host_unlock(HostLock *l) { pthread_mutex_unlock(l); }

void host_cond_init(HostCond *c) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);  /* timeouts don't jump with the wall clock */
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}
void host_cond_signal(HostCond *c) { pthread_cond_signal(c); }
void host_cond_broadcast(HostCond *c) { pthread_cond_broadcast(c); }
void host_cond_destroy(HostCond *c) { pthread_cond_destroy(c); }

void host_cond_wait(HostCond *c, HostLock *l, int64_t timeout_ns) {
    if (timeout_ns < 0) {
        pthread_cond_wait(c, l);
        return;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t ns = ts.tv_nsec + timeout_ns % 1000000000;
    ts.tv_sec += (time_t)(timeout_ns / 1000000000 + ns / 1000000000);
    ts.tv_nsec = (long)(ns % 1000000000);
#if defined(__GLIBC__) && __GLIBC_PREREQ(2, 30)
    /* the clock said here: a condition made with HOST_COND_INIT counts by the wall clock, where this time is long past, and
     * every wait on it came back at once */
    pthread_cond_clockwait(c, l, CLOCK_MONOTONIC, &ts);
#else
    pthread_cond_timedwait(c, l, &ts);
#endif
}

typedef struct {
    void (*fn)(void *);
    void *arg;
} Start;

static void *thread_entry(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

int host_thread_start(void (*fn)(void *), void *arg, size_t stack_size) {
    Start *s = malloc(sizeof *s);
    if (!s) return -1;
    s->fn = fn, s->arg = arg;
    pthread_attr_t a;
    pthread_t t;
    pthread_attr_init(&a);
    /* glibc takes the thread's static thread-local storage out of its stack, and refuses a stack too small for it
     * (EINVAL): the vsync thread's 64 KiB was refused on Linux (2026-11-12). The floor is glibc's own default, 8 MiB:
     * AMD's FSR frame interpolation built for Linux (decision 0073) puts a 142 KiB frame on the GPU worker's already
     * deep stack, which overflowed its 1 MiB at the first generated frame (2026-11-14). Stack pages are only used
     * when touched, so the floor costs address space, not memory. */
    if (stack_size < ((size_t)8 << 20)) stack_size = (size_t)8 << 20;
    pthread_attr_setstacksize(&a, stack_size);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&t, &a, thread_entry, s);
    pthread_attr_destroy(&a);
    if (r) fprintf(stderr, "yw4: host: pthread_create (stack %zu): %s\n", stack_size, strerror(r));
    if (r) free(s);
    return r ? -1 : 0;
}

void host_yield(void) { sched_yield(); }

static void (*crash_report)(const char *, uint64_t, uint64_t);

#if defined(__has_include) && __has_include(<execinfo.h>)
#include <execinfo.h>
#define HAVE_BACKTRACE 1
#endif

static void crash_print_frame(const char *tag, uintptr_t a) {
    Dl_info di;
    if (!dladdr((const void *)a, &di) || !di.dli_fbase) return;
    const char *name = di.dli_fname ? strrchr(di.dli_fname, '/') : NULL;
    name = name ? name + 1 : (di.dli_fname ? di.dli_fname : "?");
    fprintf(stderr, "yw4: crash %s: %s+%#" PRIx64 "%s%s%s\n", tag, name, (uint64_t)(a - (uintptr_t)di.dli_fbase),
            di.dli_sname ? " (" : "", di.dli_sname ? di.dli_sname : "", di.dli_sname ? ")" : "");
}

/* Who called the crashing code (2026-11-29: a RADV null call on CachyOS named only its own offset, so the Vulkan call and
 * our code that made it were unknown). Two lists: the unwinder's (needs unwind tables; the driver's have them) and a scan
 * of the stack for words that point into code (works when unwinding stops), each as module+offset. */
static void crash_print_callers(const ucontext_t *uc, uint64_t pc) {
    fprintf(stderr, "yw4: crash thread %ld\n", (long)syscall(SYS_gettid));
#ifdef HAVE_BACKTRACE
    void *bt[48];
    int n = backtrace(bt, 48);
    for (int i = 0; i < n; i++) crash_print_frame("frame", (uintptr_t)bt[i]);
#endif
#if defined(__x86_64__)
    if (uc) {
        const uint64_t *sp = (const uint64_t *)(uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
        int hits = 0;
        /* a call through a null pointer leaves the caller's return address on top of the stack */
        for (int i = 0; i < 1024 && hits < 40; i++) {
            uintptr_t w = (uintptr_t)sp[i];
            if (w < 0x10000) continue;
            Dl_info di;
            if (dladdr((const void *)w, &di) && di.dli_fbase && w >= (uintptr_t)di.dli_fbase) {
                crash_print_frame("stack", w);
                hits++;
            }
        }
    }
#endif
    host_crumbs_print();
#if defined(__x86_64__)
    if (uc) {
        const greg_t *g = uc->uc_mcontext.gregs;
        fprintf(stderr, "yw4: crash regs: rip %#llx rsp %#llx rbp %#llx rax %#llx rbx %#llx rcx %#llx rdx %#llx rsi %#llx rdi %#llx\n",
                (unsigned long long)g[REG_RIP], (unsigned long long)g[REG_RSP], (unsigned long long)g[REG_RBP],
                (unsigned long long)g[REG_RAX], (unsigned long long)g[REG_RBX], (unsigned long long)g[REG_RCX],
                (unsigned long long)g[REG_RDX], (unsigned long long)g[REG_RSI], (unsigned long long)g[REG_RDI]);
        fprintf(stderr, "yw4: crash regs: r8 %#llx r9 %#llx r10 %#llx r11 %#llx r12 %#llx r13 %#llx r14 %#llx r15 %#llx\n",
                (unsigned long long)g[REG_R8], (unsigned long long)g[REG_R9], (unsigned long long)g[REG_R10],
                (unsigned long long)g[REG_R11], (unsigned long long)g[REG_R12], (unsigned long long)g[REG_R13],
                (unsigned long long)g[REG_R14], (unsigned long long)g[REG_R15]);
    }
#endif
    /* the loaded modules (code) and the big mappings (the imported pools): is an address mapped, and in what */
    FILE *m = fopen("/proc/self/maps", "r");
    if (m) {
        char line[512];
        while (fgets(line, sizeof line, m)) {
            unsigned long long lo = 0, hi = 0;
            sscanf(line, "%llx-%llx", &lo, &hi);
            int lib = strstr(line, "libvulkan") || strstr(line, "radv") || strstr(line, "libdrm") || strstr(line, "libwayland") ||
                      strstr(line, "yw4") || strstr(line, "libc.so");
            if (lib || hi - lo >= (64ull << 20)) fprintf(stderr, "yw4: crash map: %s", line);
        }
        fclose(m);
    }
    (void)uc, (void)pc;
}

static void crash_signal(int sig, siginfo_t *info, void *uc_) {
    /* The faulting instruction's address comes from the saved registers (the Windows handler gets it the same way).
     * Without it the report said "host pc 0" and the log could not name the code that crashed (2026-11-22). */
    const ucontext_t *uc = uc_;
    uint64_t pc = 0;
    if (uc) {
#if defined(__x86_64__)
        pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
        pc = (uint64_t)uc->uc_mcontext.pc;
#endif
    }
    /* Where that is in the binary: the offset from the module's base, and the nearest exported symbol if any. */
    Dl_info di;
    if (pc && dladdr((const void *)(uintptr_t)pc, &di) && di.dli_fbase) {
        const char *name = di.dli_fname ? strrchr(di.dli_fname, '/') : NULL;
        name = name ? name + 1 : (di.dli_fname ? di.dli_fname : "?");
        fprintf(stderr, "yw4: crash in %s+%#" PRIx64 "%s%s%s\n", name,
                (uint64_t)((uintptr_t)pc - (uintptr_t)di.dli_fbase), di.dli_sname ? " (" : "",
                di.dli_sname ? di.dli_sname : "", di.dli_sname ? ")" : "");
    }
    crash_print_callers(uc, pc);
    crash_report(sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS ? "bus error" : "illegal instruction", pc,
                 (uint64_t)(uintptr_t)info->si_addr);
}

void host_install_crash_handler(void (*report)(const char *, uint64_t, uint64_t)) {
    crash_report = report;
#ifdef HAVE_BACKTRACE
    void *warm[2];
    backtrace(warm, 2);  /* the first call loads the unwinder: do it now, not inside the signal handler */
#endif
    struct sigaction sa = {0};
    sa.sa_sigaction = crash_signal;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    /* Writing to a connection the other side closed (the relay's, or the terminal behind the log) is an error to handle, not
     * the end of the game */
    signal(SIGPIPE, SIG_IGN);
}

void host_timer_init(void) {}

void host_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    struct timespec ts = {(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
    while (nanosleep(&ts, &ts)) {}  /* interrupted: sleep the rest */
}

int64_t host_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int64_t host_process_age_ns(void) {
    static int64_t first;
    int64_t now = host_now_ns();
    if (!first) first = now;
    return now - first;
}

void *host_thread_self(void) {
    clockid_t *c = malloc(sizeof *c);
    if (c && pthread_getcpuclockid(pthread_self(), c)) free(c), c = NULL;
    return c;
}

int64_t host_thread_cpu_ns(void *thread) {
    struct timespec ts;
    if (!thread || clock_gettime(*(clockid_t *)thread, &ts)) return 0;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

void host_thread_release(void *thread) { free(thread); }  /* the malloc'd clockid */

void host_thread_set_priority(void *thread, int guest_priority) {
    (void)thread;
    (void)guest_priority;
}

void host_process_usage(int64_t *cpu_ns, uint64_t *rss_bytes) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    *cpu_ns = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    unsigned long pages = 0, resident = 0;
    FILE *f = fopen("/proc/self/statm", "r");
    if (f) {
        if (fscanf(f, "%lu %lu", &pages, &resident) != 2) resident = 0;
        fclose(f);
    }
    *rss_bytes = (uint64_t)resident * 4096;
}

int host_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

/* No write tracking on Linux yet (to do: soft-dirty bits or mprotect): plain reservation,
 * and every page counts as written. */
void *host_reserve_watched(uint64_t want, size_t size) {
    void *p = mmap((void *)(uintptr_t)want, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p != MAP_FAILED && p != (void *)(uintptr_t)want) {
        munmap(p, size);
        fprintf(stderr, "yw4: host_reserve_watched: mmap placed at %p instead of %#" PRIx64 "\n", p, want);
        return NULL;
    }
    if (p == MAP_FAILED) {
        fprintf(stderr, "yw4: host_reserve_watched: mmap at %#" PRIx64 " (%" PRIu64 " bytes) failed: %s\n",
                want, (uint64_t)size, strerror(errno));
        return NULL;
    }
    return p;
}

void host_respawn(int argc, char **argv) {
    (void)argc;
    setenv("YW4_ASLR_RETRY", "1", 1);
    execv("/proc/self/exe", argv);
}

long host_written_pages(uint64_t addr, uint64_t size, void (*fn)(uint64_t page, void *arg), void *arg) {
    (void)addr, (void)size, (void)fn, (void)arg;
    return -1;
}

int host_write_watch(uint64_t addr, uint64_t size, void (*report)(uint64_t pc, uint64_t addr)) {
    (void)addr, (void)size, (void)report;
    return -1;  /* to do: mprotect + SIGSEGV + single step */
}

int host_read_watch(uint64_t addr, uint64_t size, long reports, void (*report)(uint64_t pc, uint64_t addr)) {
    (void)addr, (void)size, (void)reports, (void)report;
    return -1;  /* Windows only for now (YW4_TRACE_AI) */
}

int host_readable(uint64_t addr, uint64_t size) {
    if (!size) return 1;
    if (addr + size < addr) return 0;
    long page = sysconf(_SC_PAGESIZE);
    uint64_t start_page = addr & ~(uint64_t)(page - 1);
    uint64_t end_page = (addr + size - 1) & ~(uint64_t)(page - 1);
    pid_t pid = getpid();
    char dummy;
    struct iovec local = {.iov_base = &dummy, .iov_len = 1};
    for (uint64_t p = start_page;; p += (uint64_t)page) {
        struct iovec remote = {.iov_base = (void *)(uintptr_t)p, .iov_len = 1};
        if (process_vm_readv(pid, &local, 1, &remote, 1, 0) != 1) return 0;
        if (p == end_page) break;
    }
    return 1;
}
#endif
