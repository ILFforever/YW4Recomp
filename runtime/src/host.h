/* Host threads, locks, condition variables and a monotonic clock: the little the kernel
 * needs from the host OS, for Windows and Linux. Private to the runtime. */
#ifndef HOST_H
#define HOST_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "c11_keywords.h"

#ifdef _WIN32
/* SRWLOCK and CONDITION_VARIABLE are one pointer each; zero is their initial state. */
typedef struct { void *p; } HostLock;
typedef struct { void *p; } HostCond;
#define HOST_LOCK_INIT {0}
#define HOST_COND_INIT {0}
#else
#include <pthread.h>
typedef pthread_mutex_t HostLock;
typedef pthread_cond_t HostCond;
#define HOST_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define HOST_COND_INIT PTHREAD_COND_INITIALIZER
#endif

/* Breadcrumbs: the last 16 steps this thread took (a label and two numbers), printed by the crash handler so a crash
 * inside a driver says what the game was doing (2026-11-29, issue #26). One store per step: cheap enough for every command. */
typedef struct { const char *what; uint64_t a, b; } HostCrumb;
extern _Thread_local HostCrumb host_crumbs[16];
extern _Thread_local unsigned host_crumb_n;
static inline void host_crumb(const char *what, uint64_t a, uint64_t b) {
    HostCrumb *c = &host_crumbs[host_crumb_n++ & 15];
    c->what = what, c->a = a, c->b = b;
}
void host_crumbs_print(void);  /* newest first, to stderr (the crash handlers) */

void host_lock_init(HostLock *l);
void host_lock(HostLock *l);
int host_trylock(HostLock *l);  /* 1: taken; 0: someone holds it (doesn't wait) */
void host_unlock(HostLock *l);

void host_cond_init(HostCond *c);
void host_cond_signal(HostCond *c);
void host_cond_broadcast(HostCond *c);  /* wakes every waiter */
void host_cond_destroy(HostCond *c);  /* no one may wait on it any more */
/* Releases l, waits for a signal or at most timeout_ns (< 0: no limit), takes l again.
 * May wake early (spurious wake-ups): callers re-check their condition. */
void host_cond_wait(HostCond *c, HostLock *l, int64_t timeout_ns);

/* Runs fn(arg) on a new detached host thread; 0 on success. */
int host_thread_start(void (*fn)(void *), void *arg, size_t stack_size);
void host_yield(void);

/* Calls report(what, host pc, faulting address) when the process crashes (access
 * violation, segmentation fault...). report should not return. */
void host_install_crash_handler(void (*report)(const char *what, uint64_t pc, uint64_t addr));

/* Sleeps the calling thread for ns (no-op for ns <= 0), to well under a millisecond. */
void host_sleep_ns(int64_t ns);

/* Once at start-up: makes timed waits precise (Windows: 1 ms system timer instead of 15.6). */
void host_timer_init(void);

/* Nanoseconds from an arbitrary start, never going backwards. */
int64_t host_now_ns(void);
/* The calling thread's CPU time so far, split into its own code (user) and the kernel's on its behalf (sys), plus its
 * page faults (minor = no disk, major = disk) and context switches (voluntary = it waited, involuntary = it was
 * preempted). Windows has no per-thread faults or switches: those are -1. Returns -1 when nothing is known. */
typedef struct { int64_t user_ns, sys_ns; long minflt, majflt, nvcsw, nivcsw; } HostThreadUsage;
int host_thread_usage(HostThreadUsage *u);
/* Nanoseconds since this process was created (Windows: before its DLLs loaded; elsewhere: since the first call). */
int64_t host_process_age_ns(void);
/* Start-up timing (log.c): a "yw4: boot: <ms since the process was created> ms: <what>" line. */
void yw4_boot_mark(const char *what);
/* The machine's OS, CPU, RAM, disk and display session: "yw4: system: ..." lines at the start of every log (sysinfo.c). */
void yw4_sysinfo_dump(void);

/* This process's CPU time so far (user + kernel, all threads) and its memory in use (working set), for the performance log. */
void host_process_usage(int64_t *cpu_ns, uint64_t *rss_bytes);
/* The number of logical processors (at least 1). */
int host_cpu_count(void);
/* A handle to the calling thread, and the CPU time (user + kernel) a thread has used so far. */
void *host_thread_self(void);
int64_t host_thread_cpu_ns(void *thread);
/* Frees a handle from host_thread_self (NULL is fine); `thread` is not valid afterwards. */
void host_thread_release(void *thread);
/* Sets the host priority of `thread` (or calling thread if NULL) based on guest priority (0..63). */
void host_thread_set_priority(void *thread, int guest_priority);

/* Address space at exactly `want` with no memory behind it yet, in which the host tracks
 * which pages get written (Windows: MEM_WRITE_WATCH). NULL if the range is taken. */
void *host_reserve_watched(uint64_t want, size_t size);
/* Pages of [addr, addr + size) written since the last call for them: fn(page address) for
 * each, then their tracking starts over. Returns the number of pages, or -1 where the host
 * can't track writes (then anything may have changed). */
long host_written_pages(uint64_t addr, uint64_t size, void (*fn)(uint64_t page, void *arg), void *arg);
/* Can [addr, addr + size) be read now (committed, readable)? For diagnostics. */
int host_readable(uint64_t addr, uint64_t size);
/* Diagnostics: report(host pc, address) on the writing thread for each write to
 * [addr, addr + size) (one watch per process; Windows only). 0 if armed. */
int host_write_watch(uint64_t addr, uint64_t size, void (*report)(uint64_t pc, uint64_t addr));
/* A read watchpoint: report (on the reading thread) up to `reports` reads of [addr, addr + size). 0, or -1. */
int host_read_watch(uint64_t addr, uint64_t size, long reports, void (*report)(uint64_t pc, uint64_t addr));

/* Writes a file safely: host_file_sync puts f's data on the disk (fflush, then fsync / _commit); host_replace_file
 * renames tmp over path in one step, so there is never a moment with no file or half a file (Windows' rename()
 * refuses an existing target). Both 0 on success. Usage: write path.tmp, sync, fclose, replace. */
int host_file_sync(FILE *f);
int host_replace_file(const char *tmp, const char *path);
#ifdef _WIN32
/* A narrow path (the process's code page, as fopen reads it: UTF-8 with yw4.manifest) as UTF-16 for the _w file
 * functions; 0 on success, -1 if it doesn't fit in n characters or isn't valid in that code page. */
int host_wide_path(const char *path, wchar_t *out, int n);
#endif

/* Relaunches the current process with a fresh ASLR layout (one retry on memory collision). */
void host_respawn(int argc, char **argv);

/* exit() that says in the log where it came from (and, on Windows, how much memory was left):
 * every exit of the runtime goes through it, so a run that ends without a "crash" line still
 * names what ended it (2026-11-09: a run ended without a word, from one of the silent ones). */
YW4_NORETURN void yw4_exit(int code, const char *file, int line);

#endif
