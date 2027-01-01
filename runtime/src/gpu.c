/* The draw path: NVN command lists run on Vulkan (decision 0021).
 *
 * Memory: every memory pool is imported with VK_EXT_external_memory_host and covered by
 * one VkBuffer, so an NVN buffer address is (that buffer, offset) and the GPU reads and
 * writes the game's memory in place. Textures are VkImages, one per NVN texture, made at
 * first use: those in CPU-no-access pools (render targets) are only ever written by the
 * GPU; the others are uploaded from the game's memory (de-swizzled with tegra.c) when made
 * and again after WriteTexels changes them.
 *
 * Execution: gpu_execute records one Vulkan command buffer per NVN command list and submits
 * it, signalling a timeline semaphore with the submission's number; NVN syncs wait for
 * numbers. Every image stays in layout GENERAL and a full memory barrier separates the
 * operations: simple and correct; finer barriers when profiling asks for them. Draws are
 * in gpu_draw.c.
 *
 * The NVN -> Vulkan format table follows LAS Recomp (runtime/nvn/vulkan/textures.c; MIT, see
 * third_party/lasrecomp), as does the sampler translation.
 */
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __x86_64__
#include <emmintrin.h>
#endif

#include "bindings.h"
#include "events.h"
#include "gbuffer.h"
#include "gpu_dlssg.h"
#include "gpu_fg.h"
#include "gpu_sample.h"
#include "post.h"
#include "gpu_internal.h"
#include "host.h"
#include "kernel.h"
#include "settings.h"
#include "shadow.h"
#include "tegra.h"
#include "window.h"

static int ready;
static HostLock gpu_lock = HOST_LOCK_INIT;  /* recording and submitting */
static VkCommandPool cmd_pool;
static VkSemaphore timeline;
static uint64_t submitted;  /* number of the last submission */

/* Command buffers in a ring; each slot also owns what its submission needs until it has
 * run: descriptor pools and staging memory. */
enum { RING = 16, MAX_DESC_POOLS = 16 };
/* Staging memory: uploads are packed into blocks of STAGING_BLOCK bytes (a bigger upload gets a block of its own),
 * as many blocks as a submission needs. Each upload used to be a buffer and an allocation of its own, at most 256 a
 * submission: a late-game area reloading after a Diary save made more and the game stopped ("more than 256 uploads
 * in one submission", owner 2026-11-17). Each upload starts at a multiple of STAGING_ALIGN: a buffer-to-image
 * copy's offset must be a multiple of 4 and of the texel block's size (1, 2, 3, 4, 6, 8, 12 or 16 bytes). */
#define STAGING_BLOCK ((VkDeviceSize)4 << 20)  /* small: up to RING submissions keep theirs until the slot comes round */
#define STAGING_ALIGN ((VkDeviceSize)768)
typedef struct {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *ptr;
    VkDeviceSize size, used;
} StagingBlock;
/* Blocks of the default size that a finished submission gave back, for the next uploads: making a block (allocating,
 * mapping, and the page faults of its first use) was most of a loading burst's time when the CPU copies geometry
 * (decision 0091, on 2026-12-02). STAGING_KEPT blocks at most: 128 MiB. */
enum { STAGING_KEPT = 32 };
static StagingBlock block_free[STAGING_KEPT];
static int nblock_free;
typedef struct {
    VkCommandBuffer cb;
    uint64_t seq;  /* the submission that last used it */
    VkDescriptorPool desc[MAX_DESC_POOLS];
    int ndesc;
    StagingBlock *blocks;  /* the submission's staging memory (grown as needed, freed when the slot comes round) */
    int nblocks, blocks_cap;
    /* YW4_DETILE_CHECK=1: the GPU's de-tiled bytes and the CPU's for the same levels, compared when the slot
     * comes round again (the GPU done) */
    struct {
        const uint8_t *gpu, *cpu;
        VkDeviceSize n;
    } checks[64];
    int nchecks;
} Slot;
static Slot ring[RING];
static int ring_next;
static Slot *cur;  /* the slot being recorded */

/* GPU timing (YW4 performance log): each submission writes a timestamp at its start and end
 * into its slot's pair of queries; the results are read once the submission has completed
 * and added up per frame. */
static VkQueryPool qpool;
static double ts_period_ns;  /* nanoseconds per timestamp tick; 0 = no timestamps */
typedef struct {
    int slot;
    uint64_t seq, frame;
} PendingTime;
static PendingTime pending[64];
static int npending;
typedef struct {
    uint64_t frame, busy, first, last;  /* ticks */
    int used;
} FrameTime;
static FrameTime frame_times[32];
static uint64_t present_count;  /* frames presented */

static void gpu_crash_report(VkResult r);

void gpu_fatal(const char *what, VkResult r) {
    fprintf(stderr, "yw4: gpu: %s failed (VkResult %d)\n", what, (int)r);
    gpu_crash_report(r);
    yw4_exit(3, __FILE__, __LINE__);
}

void gpu_stop(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "yw4: gpu: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, " (not supported yet)\n");
    va_end(ap);
    char text[600];
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    yw4_event_text("fatal", 0, "text", text);
    yw4_exit(3, __FILE__, __LINE__);
}

/* Start-up (2026-11-11): the guest boots on its thread while Vulkan and Streamline start on the main one
 * (window.c), ~2 s of each that used to run one after the other. The guest needs nothing of the GPU until its
 * first command list, except that it makes memory pools; so gpu_ready(), which every guest path into the draw
 * path asks first, waits until the start is over (gpu_start_done: with or without a GPU), and pools made before
 * that are kept in a list and imported then. */
static HostLock start_lock = HOST_LOCK_INIT;
static HostCond start_cond = HOST_COND_INIT;
static int start_done;
enum { EARLY_POOLS = 64 };
static NvnPool *early_pools[EARLY_POOLS];
static int nearly;

int gpu_ready(void) {
    if (!__atomic_load_n(&start_done, __ATOMIC_ACQUIRE)) {
        host_lock(&start_lock);
        while (!start_done) host_cond_wait(&start_cond, &start_lock, -1);
        host_unlock(&start_lock);
    }
    return ready;
}

static void pool_import(NvnPool *p);

void gpu_start_done(void) {
    host_lock(&start_lock);
    for (int i = 0; ready && i < nearly; i++) pool_import(early_pools[i]);
    nearly = 0;
    __atomic_store_n(&start_done, 1, __ATOMIC_RELEASE);
    host_cond_broadcast(&start_cond);
    host_unlock(&start_lock);
}

void gpu_init(void) {
    if (!vk.host_import) return;
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = vk.queue_family};
    CHECK(vkCreateCommandPool(vk.device, &pci, NULL, &cmd_pool));
    for (int i = 0; i < RING; i++) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = cmd_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
        CHECK(vkAllocateCommandBuffers(vk.device, &ai, &ring[i].cb));
    }
    VkSemaphoreTypeCreateInfo tci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                     .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &tci};
    CHECK(vkCreateSemaphore(vk.device, &sci, NULL, &timeline));
    if (vk.props.limits.timestampComputeAndGraphics && vk.props.limits.timestampPeriod > 0) {
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                    .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * RING};
        if (vkCreateQueryPool(vk.device, &qi, NULL, &qpool) == VK_SUCCESS)
            ts_period_ns = vk.props.limits.timestampPeriod;
    }
    ready = 1;
    fprintf(stderr, "yw4: gpu: draw path on (decision 0021)\n");
    gpu_pcache_init();
    gpu_prebuild_start();
}

/* ================================================================== submissions */

uint64_t gpu_submitted(void) { return __atomic_load_n(&submitted, __ATOMIC_ACQUIRE); }

static uint64_t completed(void) {
    uint64_t v = 0;
    CHECK(vkGetSemaphoreCounterValue(vk.device, timeline, &v));
    return v;
}

_Thread_local int gpu_in_work;

int gpu_wait(uint64_t seq, uint64_t timeout_ns) {
    if (!ready || completed() >= seq) return 0;
    VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1,
                              .pSemaphores = &timeline, .pValues = &seq};
    int64_t t0 = host_now_ns();
    VkResult r = vkWaitSemaphores(vk.device, &wi, timeout_ns);
    if (gpu_in_work) gpu_stall_add(STALL_WAIT, host_now_ns() - t0);
    if (r == VK_TIMEOUT) return 2;
    if (r != VK_SUCCESS) gpu_fatal("vkWaitSemaphores", r);
    return 1;
}

/* Adds the timestamps of every completed submission to its frame. gpu_lock held. */
static void collect_times(void) {
    if (!ts_period_ns) return;
    uint64_t done = completed();
    for (int i = 0; i < npending;) {
        PendingTime p = pending[i];
        if (p.seq > done) {
            i++;
            continue;
        }
        uint64_t t[2];
        if (vkGetQueryPoolResults(vk.device, qpool, (uint32_t)p.slot * 2, 2, sizeof t, t, sizeof t[0],
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] >= t[0]) {
            FrameTime *f = &frame_times[p.frame % 32];
            if (!f->used || f->frame != p.frame) *f = (FrameTime){.frame = p.frame, .first = t[0], .used = 1};
            f->busy += t[1] - t[0];
            if (t[0] < f->first) f->first = t[0];
            if (t[1] > f->last) f->last = t[1];
        }
        gpu_passes_collect(p.slot);
        pending[i] = pending[--npending];
    }
}

/* The performance log's GPU times (perf.c, on the presenting thread). It never waits for the GPU lock: the GPU
 * thread holds it while it turns a frame's commands into Vulkan's, and waiting for it here was 28% of the main
 * thread's time in the busy street (2026-11-02, YW4_PROFILE). Without the lock, the times begin() collected. */
int gpu_frame_time(uint64_t frame, double *busy_ms, double *span_ms) {
    if (!ready || !ts_period_ns) return 0;
    FrameTime f;
    if (host_trylock(&gpu_lock)) {
        collect_times();
        f = frame_times[frame % 32];
        host_unlock(&gpu_lock);
    } else {
        f = frame_times[frame % 32];  /* may be mid-update: a log figure, checked by its frame below */
    }
    if (!f.used || f.frame != frame) return 0;
    *busy_ms = (double)f.busy * ts_period_ns / 1e6;
    *span_ms = (double)(f.last - f.first) * ts_period_ns / 1e6;
    return 1;
}

/* ================================================================== the copy ring (decision 0091)
 *
 * One big buffer. The CPU writes copies of the game's data into it while it records a command buffer, and the GPU
 * reads them. The rule that keeps it safe: the CPU never writes a byte that an unfinished submission may still read.
 *
 * In plain words:
 * - Positions only count up. Position p is byte p % cr_size of the buffer. A block never crosses the end of the
 *   buffer: if it would, it starts again at byte 0.
 * - The live bytes are the ones from cr_tail up to cr_head. They may still be in use.
 * - When a submission is sent, it gets a mark: its number and the head at that moment. Its bytes lie between the
 *   previous mark's end and its own end. Marks are kept in the order they were sent.
 * - A mark's bytes are free once its submission has finished. Then cr_tail moves past them.
 * - Before writing a block, free what has finished. If there is still no room, wait for the oldest submission.
 *   That is safe: the GPU finishes submissions in order.
 * - Bytes written for the command buffer still being recorded have no mark yet, and that submission cannot be waited
 *   for. If a block needs those bytes, the ring is too small for one submission: gpu_copy_alloc returns NULL and the
 *   caller takes its old path. The log says so.
 */
enum { CR_MARKS = 64 };
typedef struct {
    uint64_t seq;       /* the submission */
    VkDeviceSize end;   /* the head when it was sent: its bytes end here (a position, not a byte offset) */
} CrMark;
static VkBuffer cr_buf;
static VkDeviceMemory cr_mem;
static uint8_t *cr_ptr;             /* the buffer's memory, mapped for the whole run; NULL until made */
static VkDeviceSize cr_size, cr_head, cr_tail, cr_marked;  /* cr_marked: cr_head at the last mark */
static CrMark cr_marks[CR_MARKS];   /* a circular queue, oldest first */
static int cr_mark_at, cr_mark_n;
static int cr_failed, cr_full_logged;
static int cr_waits;

/* A memory type that the CPU can write and the GPU reads fast: device local and host visible, in a heap of at least
 * 256 MiB (resizable BAR). UINT32_MAX if none. */
static uint32_t cr_video_type(uint32_t bits) {
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(vk.gpu, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if (!(bits & (1u << i)) || (mp.memoryTypes[i].propertyFlags & want) != want) continue;
        if (mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size >= (VkDeviceSize)256 << 20) return i;
    }
    return UINT32_MAX;
}

/* Makes the buffer once (YW4_COPY_RING_MB megabytes, 64 by default). gpu_lock held. 0 if it can't be made. */
static int cr_make(void) {
    if (cr_ptr) return 1;
    if (cr_failed) return 0;
    long mb = 64;
    const char *e = getenv("YW4_COPY_RING_MB");
    if (e && *e) mb = atol(e);
    if (mb < 1) mb = 1;
    VkDeviceSize size = (VkDeviceSize)mb << 20;
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                              .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                       VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void *ptr = NULL;
    const char *where = "video", *why = NULL;
    VkResult r = vkCreateBuffer(vk.device, &bci, NULL, &buf);
    if (r == VK_SUCCESS) {
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(vk.device, buf, &mr);
        /* YW4_COPY_RING_VIDEO=0: system memory even where video memory is offered (tests) */
        const char *v = getenv("YW4_COPY_RING_VIDEO");
        uint32_t type = v && *v == '0' ? UINT32_MAX : cr_video_type(mr.memoryTypeBits);
        if (type == UINT32_MAX) {
            where = "system";
            type = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        if (type == UINT32_MAX) why = "no memory type the CPU can write", r = VK_ERROR_FEATURE_NOT_PRESENT;
        else {
            VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                        .memoryTypeIndex = type};
            r = vkAllocateMemory(vk.device, &mai, NULL, &mem);
            if (r == VK_SUCCESS) r = vkBindBufferMemory(vk.device, buf, mem, 0);
            if (r == VK_SUCCESS) r = vkMapMemory(vk.device, mem, 0, VK_WHOLE_SIZE, 0, &ptr);
            if (r != VK_SUCCESS) why = "allocating or mapping it failed";
        }
    } else {
        why = "creating the buffer failed";
    }
    if (why) {
        fprintf(stderr, "yw4: gpu: copy ring not made (%s, VkResult %d): the GPU reads the game's memory\n", why, (int)r);
        if (mem) vkFreeMemory(vk.device, mem, NULL);
        if (buf) vkDestroyBuffer(vk.device, buf, NULL);
        cr_failed = 1;
        return 0;
    }
    cr_buf = buf, cr_mem = mem, cr_ptr = ptr, cr_size = size;
    fprintf(stderr, "yw4: gpu: copy ring %u MiB in %s memory\n", (unsigned)mb, where);
    return 1;
}

/* Drops the oldest mark: its submission has finished, so its bytes are free. */
static void cr_pop(void) {
    cr_tail = cr_marks[cr_mark_at].end;
    cr_mark_at = (cr_mark_at + 1) % CR_MARKS;
    cr_mark_n--;
}

/* Waits for the oldest mark's submission, then drops it. Logs the first wait and every 100th. gpu_lock held. */
static void cr_wait_oldest(void) {
    cr_waits++;
    if (cr_waits == 1 || cr_waits % 100 == 0)
        fprintf(stderr, "yw4: gpu: copy ring waited for the GPU (%d times so far)\n", cr_waits);
    gpu_wait(cr_marks[cr_mark_at].seq, UINT64_MAX);
    cr_pop();
}

/* Makes room so that the bytes [cr_tail, end) fit in the buffer. Waits for submissions as needed. Returns 0, without
 * waiting, if that is not possible even when every mark is dropped: the rest belongs to the unsent command buffer. */
static int cr_make_room(VkDeviceSize end) {
    VkDeviceSize last = cr_mark_n ? cr_marks[(cr_mark_at + cr_mark_n - 1) % CR_MARKS].end : cr_tail;
    if (end - last > cr_size) return 0;
    while (end - cr_tail > cr_size) cr_wait_oldest();  /* ends: once every mark is dropped, cr_tail == last */
    return 1;
}

/* How many submissions have been sent (decision 0091 step 3: a copy made in one submission can be reused in it). */
uint64_t gpu_copy_gen;

uint64_t gpu_copy_submission(void) { return gpu_copy_gen; }

/* A submission has been sent (submit, after vkQueueSubmit): count it, and give it a mark if it has copies in it.
 * gpu_lock held. */
void gpu_copy_ring_submitted(uint64_t seq) {
    gpu_copy_gen++;
    if (!cr_ptr || cr_head == cr_marked) return;
    /* the finished ones go first (one question to the driver a submission, not one a copy: gpu_copy_alloc) */
    if (cr_mark_n) {
        uint64_t done = completed();
        while (cr_mark_n && done >= cr_marks[cr_mark_at].seq) cr_pop();
    }
    if (cr_mark_n == CR_MARKS) cr_wait_oldest();  /* the queue is full: this one must wait (it never happens in practice) */
    cr_marks[(cr_mark_at + cr_mark_n) % CR_MARKS] = (CrMark){seq, cr_head};
    cr_mark_n++;
    cr_marked = cr_head;
}

/* `size` bytes in the copy ring for the command buffer being recorded. `align` is the start's alignment (at least 16).
 * Returns where the CPU writes the bytes; *buf and *off say where the GPU reads them. NULL if the ring can't give the
 * bytes: the caller then takes its old path. gpu_lock held. */
void *gpu_copy_alloc(VkDeviceSize size, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    if (!cr_make()) return NULL;
    if (size > cr_size) return NULL;
    if (align < 16) align = 16;
    VkDeviceSize at = (cr_head + align - 1) / align * align;
    if (at % cr_size + size > cr_size) at = (at / cr_size + 1) * cr_size;  /* no wrap across the end: start again at 0 */
    /* Short of room: first free what has finished, without waiting. Only then: completed() asks the driver, and asking
     * at every copy (thousands a frame) cost ~1.5 ms a frame on the GPU worker (2026-11-30, step 3). */
    if (at + size - cr_tail > cr_size) {
        uint64_t done = cr_mark_n ? completed() : 0;
        while (cr_mark_n && done >= cr_marks[cr_mark_at].seq) cr_pop();
    }
    if (at + size - cr_tail > cr_size && !cr_make_room(at + size)) {
        if (!cr_full_logged) {
            cr_full_logged = 1;
            fprintf(stderr, "yw4: gpu: copy ring full within one submission (%u MiB): copies fall back to the game's "
                            "memory (a bigger YW4_COPY_RING_MB)\n", (unsigned)(cr_size >> 20));
        }
        return NULL;
    }
    cr_head = at + size;
    *buf = cr_buf, *off = at % cr_size;
    return cr_ptr + at % cr_size;
}

/* The next slot of the ring, its command buffer begun; waits if the GPU still runs it, then
 * frees what its last submission used. gpu_lock held. */
static void geo_reset_if_full(void);

static VkCommandBuffer begin(void) {
    Slot *s = &ring[ring_next];
    ring_next = (ring_next + 1) % RING;
    gpu_wait(s->seq, UINT64_MAX);
    geo_reset_if_full();
    collect_times();  /* before the slot's queries are reset below */
    for (int i = 0; i < s->ndesc; i++) CHECK(vkResetDescriptorPool(vk.device, s->desc[i], 0));
    for (int i = 0; i < s->nchecks; i++) {  /* YW4_DETILE_CHECK: before their staging buffers go */
        static long checked, wrong;
        int bad = memcmp(s->checks[i].gpu, s->checks[i].cpu, s->checks[i].n) != 0;
        checked++, wrong += bad;
        if (bad || checked % 500 == 0)
            fprintf(stderr, "yw4: detile check: %ld textures, %ld differ%s\n", checked, wrong, bad ? " (this one)" : "");
    }
    s->nchecks = 0;
    for (int i = 0; i < s->nblocks; i++) {
        StagingBlock *k = &s->blocks[i];
        if (k->size == STAGING_BLOCK && nblock_free < STAGING_KEPT) {  /* kept for the next upload: new memory is slow */
            k->used = 0;
            block_free[nblock_free++] = *k;
            continue;
        }
        vkDestroyBuffer(vk.device, k->buf, NULL);
        vkFreeMemory(vk.device, k->mem, NULL);
    }
    s->nblocks = 0;
    CHECK(vkResetCommandBuffer(s->cb, 0));
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(s->cb, &bi));
    if (ts_period_ns) {
        uint32_t q = (uint32_t)(s - ring) * 2;
        vkCmdResetQueryPool(s->cb, qpool, q, 2);
        vkCmdWriteTimestamp(s->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qpool, q);
    }
    gpu_passes_begin(s->cb, (int)(s - ring));
    gpu_dynamic_forget();  /* a new command buffer: no dynamic state set yet */
    s->seq = submitted + 1;
    cur = s;
    return s->cb;
}

/* the slowest single vkQueueSubmit since the last stall line / thread line (issue #30: one slow list, or all?) */
static int64_t submit_max_stall, submit_max_thread;
static void gpu_submit_max(int64_t ns) {
    if (ns > submit_max_stall) submit_max_stall = ns;  /* the GPU thread only (under gpu_lock) */
    if (ns > submit_max_thread) submit_max_thread = ns;
}

static void submit(VkCommandBuffer cb) {
    gpu_passes_end(cb);
    if (ts_period_ns && cur) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qpool, (uint32_t)(cur - ring) * 2 + 1);
    int phase_was = gpu_phase_set(GPU_PHASE_END);
    int64_t te = host_now_ns();
    CHECK(vkEndCommandBuffer(cb));
    gpu_stall_add(STALL_END, host_now_ns() - te);
    uint64_t seq = submitted + 1;
    VkTimelineSemaphoreSubmitInfo ts = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                        .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &seq};
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ts, .commandBufferCount = 1,
                       .pCommandBuffers = &cb, .signalSemaphoreCount = 1, .pSignalSemaphores = &timeline};
    host_lock(&vk.queue_lock);
    gpu_phase_set(GPU_PHASE_SUBMIT);
    int64_t tq = host_now_ns();  /* after the queue lock: the driver's time alone (issue #30) */
#ifdef __x86_64__
    if (cr_ptr) _mm_sfence();  /* the copy ring's streaming stores (gpu_draw.c): all written before the GPU reads */
#endif
    VkResult r = vkQueueSubmit(vk.queue, 1, &si, VK_NULL_HANDLE);
    int64_t took = host_now_ns() - tq;
    gpu_stall_add(STALL_SUBMIT, took);
    gpu_submit_max(took);
    host_unlock(&vk.queue_lock);
    gpu_phase_set(phase_was);
    if (r == VK_ERROR_DEVICE_LOST) {
        fprintf(stderr, "yw4: gpu: device lost in submission %" PRIu64 "\n", seq);
        gpu_crash_report(r);
        yw4_exit(3, __FILE__, __LINE__);
    }
    if (r != VK_SUCCESS) gpu_fatal("vkQueueSubmit", r);
    __atomic_store_n(&submitted, seq, __ATOMIC_RELEASE);
    gpu_copy_ring_submitted(seq);
    if (ts_period_ns && cur && npending < 64) pending[npending++] = (PendingTime){(int)(cur - ring), seq, present_count + 1};
    cur = NULL;
}

int gpu_vertex_format_ok(VkFormat f, const char *where, uint32_t loc) {
    enum { KNOWN = 256 };
    static int8_t ok[KNOWN];  /* 0 not asked yet, 1 supported, -1 not (logged) */
    if (f == VK_FORMAT_UNDEFINED) return 1;
    if ((unsigned)f >= KNOWN) return 1;  /* the extension formats: none of the game's */
    int8_t v = __atomic_load_n(&ok[f], __ATOMIC_ACQUIRE);
    if (!v) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(vk.gpu, f, &fp);
        v = fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT ? 1 : -1;
        int8_t unset = 0;
        if (__atomic_compare_exchange_n(&ok[f], &unset, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && v < 0)
            fprintf(stderr, "yw4: gpu: vertex format %d not supported for vertex input on this GPU (%s, location %u): "
                    "undefined values there\n", (int)f, where, loc);
    }
    return v > 0;
}

void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL,
                         0, NULL);
}

VkDescriptorSet gpu_alloc_set(VkDescriptorSetLayout layout) {
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1,
                                      .pSetLayouts = &layout};
    VkDescriptorSet set;
    if (cur->ndesc) {
        ai.descriptorPool = cur->desc[cur->ndesc - 1];
        VkResult r = vkAllocateDescriptorSets(vk.device, &ai, &set);
        if (r == VK_SUCCESS) return set;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) gpu_fatal("vkAllocateDescriptorSets", r);
    }
    if (cur->ndesc == MAX_DESC_POOLS) gpu_stop("more than %d descriptor pools in one submission", MAX_DESC_POOLS);
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 16384},
                                    {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 512}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4096,
                                      .poolSizeCount = 4, .pPoolSizes = sizes};
    CHECK(vkCreateDescriptorPool(vk.device, &pci, NULL, &cur->desc[cur->ndesc]));
    ai.descriptorPool = cur->desc[cur->ndesc++];
    CHECK(vkAllocateDescriptorSets(vk.device, &ai, &set));
    return set;
}

/* `size` bytes of host-visible memory, alive until the current submission has run: the buffer it is in and where in
 * it it starts (*base) for the copy commands, and the bytes to write. */
static void *staging(VkDeviceSize size, VkBuffer *buf, VkDeviceSize *base) {
    StagingBlock *k = cur->nblocks ? &cur->blocks[cur->nblocks - 1] : NULL;
    VkDeviceSize at = k ? (k->used + STAGING_ALIGN - 1) / STAGING_ALIGN * STAGING_ALIGN : 0;
    if (!k || at + size > k->size) {  /* a new block */
        if (cur->nblocks == cur->blocks_cap) {
            int cap = cur->blocks_cap ? cur->blocks_cap * 2 : 8;
            StagingBlock *grown = realloc(cur->blocks, (size_t)cap * sizeof *grown);
            if (!grown) gpu_stop("out of host memory for %d staging blocks", cap);
            cur->blocks = grown, cur->blocks_cap = cap;
        }
        k = &cur->blocks[cur->nblocks];
        if (size <= STAGING_BLOCK && nblock_free) {  /* one given back */
            *k = block_free[--nblock_free];
            cur->nblocks++;
            k->used = size;
            *buf = k->buf, *base = 0;
            return k->ptr;
        }
        memset(k, 0, sizeof *k);
        k->size = size > STAGING_BLOCK ? size : STAGING_BLOCK;
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = k->size,
                                  /* also what copies of the game's memory are used for (gpu_copy_or_stage) */
                                  .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                           VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
        CHECK(vkCreateBuffer(vk.device, &bci, NULL, &k->buf));
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(vk.device, k->buf, &mr);
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
            .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
        CHECK(vkAllocateMemory(vk.device, &mai, NULL, &k->mem));
        CHECK(vkBindBufferMemory(vk.device, k->buf, k->mem, 0));
        void *p;
        CHECK(vkMapMemory(vk.device, k->mem, 0, VK_WHOLE_SIZE, 0, &p));
        k->ptr = p;
        cur->nblocks++;
        at = 0;
    }
    k->used = at + size;
    *buf = k->buf, *base = at;
    return k->ptr + at;
}

void *gpu_stage(VkDeviceSize size, VkBuffer *buf, VkDeviceSize *off) { return staging(size, buf, off); }

void *gpu_copy_or_stage(VkDeviceSize size, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    void *p = gpu_copy_alloc(size, align, buf, off);
    return p ? p : staging(size, buf, off);  /* a block starts at 0 and each upload at a multiple of 768 */
}

/* memcpy into the copy ring (usually video memory) with streaming stores, which go to memory without filling the CPU's
 * caches: the CPU never reads the ring. dst is 16-byte aligned. submit() orders the stores before the GPU reads them. */
void gpu_stream_copy(void *dst, const void *src, size_t n) {
#ifdef __x86_64__
    __m128i *d = dst;
    const __m128i *s = src;
    for (; n >= 64; n -= 64, d += 4, s += 4) {
        __m128i a = _mm_loadu_si128(s), b = _mm_loadu_si128(s + 1), c = _mm_loadu_si128(s + 2), e = _mm_loadu_si128(s + 3);
        _mm_stream_si128(d, a);
        _mm_stream_si128(d + 1, b);
        _mm_stream_si128(d + 2, c);
        _mm_stream_si128(d + 3, e);
    }
    for (; n >= 16; n -= 16) _mm_stream_si128(d++, _mm_loadu_si128(s++));
    if (n) memcpy(d, s, n);
#else
    memcpy(dst, src, n);
#endif
}

/* ================================================================== memory pools */

typedef struct {
    VkDeviceMemory mem;
    VkBuffer buf;
    uint32_t *page_gen;  /* per 4 KiB page: the write generation it was last seen written in */
    int untracked;       /* the host can't track writes to it: every page counts as written */
    uint32_t *flush_seq; /* per 4 KiB page: the last FlushMappedRange that covered it (flush_count's value) */
} GpuPool;

static uint32_t flush_count;  /* FlushMappedRange calls so far (gpu_note_flushed) */

/* Has a FlushMappedRange covered a page of [addr, addr + size) since flush_count was `seen`? */
static int flushed_since(const NvnPool *p, uint64_t addr, uint64_t size, uint32_t seen) {
    const GpuPool *gp = p->gpu;
    uint64_t end = addr + size < p->storage + p->size ? addr + size : p->storage + p->size;
    for (uint64_t a = (addr - p->storage) >> 12, z = (end - 1 - p->storage) >> 12; a <= z; a++)
        if (__atomic_load_n(&gp->flush_seq[a], __ATOMIC_RELAXED) > seen) return 1;
    return 0;
}

/* CPU writes to the pools (decision 0021): once a frame, the pages written since the last
 * frame get the new write generation (host_written_pages; Windows tracks writes per page).
 * A texture is uploaded again when one of its pages is newer than its last upload. This
 * catches what the game writes without WriteTexels, like the movie decoder's frames. */
static uint32_t write_gen = 1;

static void mark_written(uint64_t page, void *arg) {
    const NvnPool *p = arg;
    ((GpuPool *)p->gpu)->page_gen[(page - p->storage) >> 12] = write_gen;
}

enum { MAX_POOLS = 64 };
static NvnPool *pools[MAX_POOLS];
static int npools;
/* The pool that gpu_pool_has answered for last (every constant block asks, and a block is nearly always in the pool of
 * the one before). Cleared when a pool goes (gpu_pool_finalize), under gpu_lock like every caller. */
static uint64_t pool_hit_lo, pool_hit_hi;
/* pools[] and npools change under gpu_lock AND pool_lock (pool_import, gpu_pool_finalize), so the GPU worker reads
 * them under gpu_lock alone, and game threads (gpu_note_written, gpu_note_flushed: NVN calls) under pool_lock alone:
 * not gpu_lock, which the worker holds for a whole command list. Order: gpu_lock, then pool_lock. */
static HostLock pool_lock = HOST_LOCK_INIT;

static NvnPool *pool_of(uint64_t addr) {
    for (int i = 0; i < npools; i++)
        if (addr >= pools[i]->storage && addr < pools[i]->storage + pools[i]->size) return pools[i];
    return NULL;
}

static void scan_writes(void) {
    __atomic_add_fetch(&write_gen, 1, __ATOMIC_RELAXED);  /* gpu_note_written counts too, on game threads */
    /* Every 600 frames, the scan's cost. Slow street 2026-11-17: ~1.1-1.2 ms a frame, ~1,900 pages written, 1,092 MiB
     * walked; ~10% of the GPU worker. Splitting it over 3 helper threads did not shorten it (Windows seems to run
     * GetWriteWatch calls on one process one at a time): no fps gain, removed. */
    static int64_t ns;
    static uint64_t pages, bytes, frames;
    int64_t t0 = host_now_ns();
    for (int i = 0; i < npools; i++) {
        NvnPool *p = pools[i];
        GpuPool *g = p->gpu;
        if (p->flags & POOL_CPU_NO_ACCESS || g->untracked) continue;
        long n = host_written_pages(p->storage, p->size, mark_written, p);
        if (n < 0) g->untracked = 1;
        else pages += (uint64_t)n, bytes += p->size;
    }
    ns += host_now_ns() - t0;
    if (++frames == 600) {
        fprintf(stderr, "yw4: gpu: write scan: %.2f ms a frame, %.0f pages written a frame, %.0f MiB of pools scanned\n",
                (double)ns / 1e6 / 600, (double)pages / 600, (double)bytes / 600 / 1048576);
        ns = 0, pages = bytes = frames = 0;
    }
}

/* Where the host can't see which pages the game writes (Linux for now: host.c), a texture is uploaded again on the
 * events that change it, not on a guess. Page tracking can't work there: the pools are host memory imported into
 * the GPU driver, and amdgpu and i915 take every page of them for writing at each submission, so a write-protect
 * or a soft-dirty bit would see every page written (kernel 6.12 source, 2026-11-13). Measured on Windows with
 * YW4_REUPLOAD_LOG over 7 scenes (town, busy spots, late game, cutscene): the game rewrites a texture without
 * WriteTexels only for the title movie's planes (one level of R8: Y 1920x1080, U and V 960x540); every other
 * texture's content never changed after its first upload. So, on such a host, t is uploaded again when
 *  - a newer registration of it than the image's last upload is drawn with (the game loaded a new texture
 *    into memory an old one used: it registers it before drawing with it),
 *  - our own code wrote its pages (WriteTexels: gpu_note_written),
 *  - it is a movie plane and a sample of its content differs from the last upload's. */
static int movie_plane(const NvnTexture *t) {
    return t->format == 0x01 && t->layout.levels <= 1 && t->target == TARGET_2D;
}

/* Every 64th 8-byte word and the last: a movie frame changes nearly every texel, so this sees every new frame for
 * ~1/64 of the reading (a 1920x1080 plane: 4 KB instead of 2 MB) */
static uint64_t storage_sample(const NvnTexture *t) {
    uint64_t n = tegra_total_size(&t->layout) / 8, h = 0xcbf29ce484222325ull;
    const uint64_t *m = (const uint64_t *)(uintptr_t)t->addr;
    for (uint64_t i = 0; i < n; i += 64) h = (h ^ m[i]) * 0x100000001b3ull;
    if (n) h = (h ^ m[n - 1]) * 0x100000001b3ull;
    return h | 1;
}

void gpu_note_written(uint64_t addr, uint64_t size) {
    if (!size) return;
    host_lock(&pool_lock);  /* a game thread: the pool can't be added or freed meanwhile */
    NvnPool *p = pool_of(addr);
    if (p && p->gpu && ((GpuPool *)p->gpu)->untracked) {  /* tracked: the host saw the write itself */
        uint64_t end = addr + size < p->storage + p->size ? addr + size : p->storage + p->size;
        uint32_t gen = __atomic_add_fetch(&write_gen, 1, __ATOMIC_RELAXED);  /* newer than every upload so far */
        for (uint64_t a = (addr - p->storage) >> 12, z = (end - 1 - p->storage) >> 12; a <= z; a++)
            __atomic_store_n(&((GpuPool *)p->gpu)->page_gen[a], gen, __ATOMIC_RELAXED);
    }
    host_unlock(&pool_lock);
}

/* nvnMemoryPoolFlushMappedRange / nvnBufferFlushMappedRange: the game says the CPU wrote [addr, addr + size) for
 * the GPU (on the console a CPU-cached pool needs it). Measured for now (YW4_REUPLOAD_LOG). */
void gpu_note_flushed(uint64_t addr, uint64_t size) {
    if (!size) return;
    host_lock(&pool_lock);  /* a game thread, as gpu_note_written */
    NvnPool *p = pool_of(addr);
    if (p && p->gpu) {
        uint64_t end = addr + size < p->storage + p->size ? addr + size : p->storage + p->size;
        uint32_t seq = __atomic_add_fetch(&flush_count, 1, __ATOMIC_RELAXED);
        for (uint64_t a = (addr - p->storage) >> 12, z = (end - 1 - p->storage) >> 12; a <= z; a++)
            __atomic_store_n(&((GpuPool *)p->gpu)->flush_seq[a], seq, __ATOMIC_RELAXED);
    }
    host_unlock(&pool_lock);
}

static int untracked_changed(const NvnTexture *t, GpuImage *g) {
    if (t->reg_gen > g->reg_gen) return 1;
    NvnPool *p = pool_of(t->addr);  /* pages our own code wrote (gpu_note_written) */
    const GpuPool *gp = p->gpu;
    uint64_t end = t->addr + tegra_total_size(&t->layout);
    if (end > p->storage + p->size) end = p->storage + p->size;
    for (uint64_t a = (t->addr - p->storage) >> 12, z = (end - 1 - p->storage) >> 12; a <= z; a++)
        if (__atomic_load_n(&gp->page_gen[a], __ATOMIC_RELAXED) > g->upload_gen) return 1;
    if (movie_plane(t) && storage_sample(t) != g->sample) return 1;
    g->checked_gen = write_gen;  /* asked again this frame (gpu_needs_transfer, then image_of): the same answer */
    return 0;
}

/* Has the CPU written t's storage since its image g was last uploaded? */
static int cpu_changed(const NvnTexture *t, GpuImage *g) {
    if (!g || !t->addr || t->pool_flags & POOL_CPU_NO_ACCESS || g->checked_gen == write_gen) return 0;
    NvnPool *p = pool_of(t->addr);
    if (!p) return 0;
    const GpuPool *gp = p->gpu;
    if (gp->untracked) return untracked_changed(t, g);
    uint64_t end = t->addr + tegra_total_size(&t->layout);
    if (end > p->storage + p->size) end = p->storage + p->size;
    for (uint64_t a = (t->addr - p->storage) >> 12, z = (end - 1 - p->storage) >> 12; a <= z; a++)
        if (gp->page_gen[a] > g->upload_gen) return 1;
    g->checked_gen = write_gen;
    return 0;
}


void gpu_pool_init(NvnPool *p) {
    if (!p->size) return;
    if (!__atomic_load_n(&start_done, __ATOMIC_ACQUIRE)) {  /* Vulkan is still starting: imported when it is up */
        host_lock(&start_lock);
        if (!start_done) {
            if (nearly == EARLY_POOLS) gpu_stop("more than %d memory pools before Vulkan is up", EARLY_POOLS);
            early_pools[nearly++] = p;
            host_unlock(&start_lock);
            return;
        }
        host_unlock(&start_lock);
    }
    if (ready) pool_import(p);
}

/* YW4_POOL_IMPORT=0 (decision 0091): the game's memory pools are not imported into Vulkan. Every read the GPU makes
 * of them goes through a copy (constants, vertices and indices the game rewrites, textures, static geometry) or, for
 * data the GPU writes or that is read in place (storage buffers, occlusion counts), a small import of just those
 * pages (gpu_buffer_at). amdgpu re-checks every page of every imported buffer at each vkQueueSubmit: 1.4 GB of pools
 * was ~11.6 ms a submit on a RX 9060 XT (issue #30). Default since 2.4.0 (owner 2026-12-02): not imported;
 * YW4_POOL_IMPORT=1 brings back the old import as a fallback. */
int gpu_pool_import(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("YW4_POOL_IMPORT");
        on = e && atoi(e) > 0;
        if (on)
            fprintf(stderr, "yw4: gpu: the game's memory pools are imported (YW4_POOL_IMPORT=1, the old way)\n");
        else
            fprintf(stderr, "yw4: gpu: the game's memory is not imported: copies and small imports (YW4_POOL_IMPORT=1 = old way)\n");
    }
    return on;
}

/* A path that reads the game's memory on the GPU, or a copy of it: on by its own switch, and always when the pools
 * are not imported. */
static int copy_path_on(int *cache, const char *name) {
    if (*cache < 0) {
        const char *e = getenv(name);
        *cache = !gpu_pool_import() || (e && atoi(e) > 0);
        if (*cache) fprintf(stderr, "yw4: gpu: %s on\n", name);
    }
    return *cache;
}
static int copy_geometry_on(void) { static int on = -1; return copy_path_on(&on, "YW4_COPY_GEOMETRY"); }
static int copy_dynamic_on(void) { static int on = -1; return copy_path_on(&on, "YW4_COPY_DYNAMIC"); }
static int copy_detile_on(void) { static int on = -1; return copy_path_on(&on, "YW4_COPY_DETILE"); }

/* The game's memory at [host_addr, host_addr + size), aligned for import, as a buffer: every use the GPU makes of it. */
static void host_range_import(uint64_t host_addr, uint64_t size, VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    void *host = (void *)(uintptr_t)host_addr;
    VkMemoryHostPointerPropertiesEXT hp = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    CHECK(vkGetMemoryHostPointerPropertiesEXT(vk.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host,
                                              &hp));
    VkExternalMemoryBufferCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                 /* the game's conditional draws read its counters where they lie (gpu_query.c) */
                 (vk.conditional_rendering ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0)};
    VkBuffer buf;
    VkDeviceMemory mem;
    CHECK(vkCreateBuffer(vk.device, &bci, NULL, &buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(vk.device, buf, &mr);
    /* A HOST_CACHED type first (issue #25). The game's memory is ordinary cached CPU memory, written through the
     * CPU's caches. AMD's Windows driver lists an uncached system type (HOST_VISIBLE | HOST_COHERENT, write-combined)
     * before its cached one, and allows both for an imported pointer; the GPU's reads of the uncached one don't look
     * in the CPU's caches, so data the game had just written could be read stale: the minimap's quads, rewritten
     * every frame, went blank while riding the bike on an RX 9070 XT. NVIDIA lists one coherent system type and RADV
     * allows only its cached one, so neither changes. YW4_POOL_CACHED=0: the first allowed type, as before. */
    uint32_t bits = mr.memoryTypeBits & hp.memoryTypeBits, type = UINT32_MAX;
    static int cached = -1;
    if (cached < 0) cached = !getenv("YW4_POOL_CACHED") || atoi(getenv("YW4_POOL_CACHED"));
    if (cached) type = vk_memory_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type == UINT32_MAX) type = vk_memory_type(bits, 0);
    if (type == UINT32_MAX) gpu_stop("no memory type to import %#" PRIx64, host_addr);
    static int logged;
    if (!logged) {
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(vk.gpu, &mp);
        fprintf(stderr, "yw4: gpu: the game's memory imported as memory type %u (flags %#x; allowed types %#x)%s\n", type,
                (unsigned)mp.memoryTypes[type].propertyFlags, bits, cached ? "" : " (YW4_POOL_CACHED=0)");
        logged = 1;
    }
    VkImportMemoryHostPointerInfoEXT imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                            .pHostPointer = host};
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp,
                                .allocationSize = size, .memoryTypeIndex = type};
    CHECK(vkAllocateMemory(vk.device, &mai, NULL, &mem));
    CHECK(vkBindBufferMemory(vk.device, buf, mem, 0));
    *out_buf = buf, *out_mem = mem;
}

static void pool_import(NvnPool *p) {
    if (p->storage % vk.host_import_align || p->size % vk.host_import_align) {
        fprintf(stderr, "yw4: gpu: pool %#" PRIx64 " + %#" PRIx64 " is not aligned for import\n", p->storage, p->size);
        yw4_exit(3, __FILE__, __LINE__);
    }
    GpuPool *g = calloc(1, sizeof *g);
    if (!g) gpu_stop("out of host memory for a memory pool");
    if (gpu_pool_import()) host_range_import(p->storage, p->size, &g->buf, &g->mem);
    g->page_gen = calloc(p->size >> 12, sizeof *g->page_gen);
    g->flush_seq = calloc(p->size >> 12, sizeof *g->flush_seq);
    if (!g->page_gen || !g->flush_seq) gpu_stop("no memory for write tracking");
    if (getenv("YW4_REUPLOAD_LOG") && atoi(getenv("YW4_REUPLOAD_LOG")))
        fprintf(stderr, "yw4: reupload: pool %#" PRIx64 " + %#" PRIx64 " flags %#x\n", p->storage, p->size, p->flags);
    p->gpu = g;
    /* writes before now: uploads read them anyway. YW4_UNTRACKED=1 (tests): as a host that can't track writes
     * (Linux), so its rules run on Windows at full speed */
    static int untracked_test = -1;
    if (untracked_test < 0) untracked_test = getenv("YW4_UNTRACKED") && atoi(getenv("YW4_UNTRACKED"));
    host_lock(&gpu_lock);  /* before host_written_pages: its page list is shared with scan_writes */
    if (untracked_test || host_written_pages(p->storage, p->size, mark_written, p) < 0) g->untracked = 1;
    host_lock(&pool_lock);
    if (npools == MAX_POOLS) gpu_stop("more than %d memory pools", MAX_POOLS);  /* checked here: two threads can import */
    pools[npools++] = p;
    host_unlock(&pool_lock);
    host_unlock(&gpu_lock);
}

/* ---- small imports (YW4_POOL_IMPORT=0): the game's memory the GPU writes or reads in place, a few pages at a time.
 * A request is served by an import that holds it, else by a new one of its pages rounded out to SMALL_EXT (so
 * neighbours share it). Under gpu_lock. Freed with their pool. */
enum { SMALL_MAX = 1024, SMALL_EXT = 64 << 10 };
typedef struct {
    uint64_t lo, hi;
    VkBuffer buf;
    VkDeviceMemory mem;
} SmallImport;
static SmallImport small_imp[SMALL_MAX];
static int nsmall;

static int small_at(const NvnPool *p, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    for (int i = 0; i < nsmall; i++)
        if (addr >= small_imp[i].lo && addr + size <= small_imp[i].hi) {
            *buf = small_imp[i].buf, *off = addr - small_imp[i].lo;
            return 1;
        }
    if (nsmall == SMALL_MAX) {
        static int logged;
        if (!logged++) fprintf(stderr, "yw4: gpu: %d small imports of the game's memory: no more (logged once)\n", SMALL_MAX);
        return 0;
    }
    uint64_t lo = addr & ~(uint64_t)(SMALL_EXT - 1), hi = (addr + size + SMALL_EXT - 1) & ~(uint64_t)(SMALL_EXT - 1);
    if (lo < p->storage) lo = p->storage;
    if (hi > p->storage + p->size) hi = p->storage + p->size;
    SmallImport *s = &small_imp[nsmall];
    host_range_import(lo, hi - lo, &s->buf, &s->mem);
    s->lo = lo, s->hi = hi;
    nsmall++;
    static uint64_t total;
    total += hi - lo;
    if (nsmall <= 8 || nsmall % 100 == 0)
        fprintf(stderr, "yw4: gpu: small import %d of the game's memory: %#" PRIx64 " + %" PRIu64 " KiB (%" PRIu64 " KiB in all)\n",
                nsmall, lo, (hi - lo) >> 10, total >> 10);
    *buf = s->buf, *off = addr - lo;
    return 1;
}

static void small_forget(const NvnPool *p) {
    for (int i = 0; i < nsmall;)
        if (small_imp[i].lo >= p->storage && small_imp[i].hi <= p->storage + p->size) {
            vkDestroyBuffer(vk.device, small_imp[i].buf, NULL);
            vkFreeMemory(vk.device, small_imp[i].mem, NULL);
            small_imp[i] = small_imp[--nsmall];
        } else {
            i++;
        }
}

void gpu_pool_finalize(NvnPool *p) {
    GpuPool *g = p->gpu;
    if (!g) return;
    gpu_wait(gpu_submitted(), UINT64_MAX);
    host_lock(&gpu_lock);
    host_lock(&pool_lock);  /* after this no game thread's note can still be using g (or p, which nvn_objects frees) */
    for (int i = 0; i < npools; i++)
        if (pools[i] == p) pools[i] = pools[--npools];
    small_forget(p);  /* the GPU has run everything that used them (gpu_wait above) */
    pool_hit_lo = pool_hit_hi = 0;
    host_unlock(&pool_lock);
    host_unlock(&gpu_lock);
    if (g->buf) vkDestroyBuffer(vk.device, g->buf, NULL);
    if (g->mem) vkFreeMemory(vk.device, g->mem, NULL);
    free(g->page_gen);
    free(g->flush_seq);
    free(g);
    p->gpu = NULL;
}

/* ---- geometry in video memory (decision 0028; YW4_VRAM_GEOMETRY=0: off): the pools are the
 * game's memory imported as is, so a draw read its vertices and indices from system memory across
 * PCIe, which made the G-buffer and material passes of a busy street take 15 ms each. Here a draw's
 * vertex and index ranges get a copy in one device-local arena, made once and made again when the
 * CPU has written one of the range's pages since (write generations, as for textures). A range
 * the CPU keeps writing (UI, effects) is left in the pool after a few copies. When the arena is
 * full (or its table crowded), it is emptied at the start of the next submission. The arena has two
 * halves, filled in turn: emptying switches to the other half, which the GPU finished with long
 * ago, so the CPU doesn't wait for the work in flight (waiting made one 50 ms frame). */
enum { GEO_ARENA = 1u << 30, GEO_HALF = GEO_ARENA / 2, GEO_SLOTS = 1 << 18, GEO_DYNAMIC = 4 };
typedef struct {
    uint64_t addr, size, at;     /* the range, and where its copy is in the arena */
    uint32_t copied_gen, checked_gen;
    uint32_t copies;             /* made again this many times: GEO_DYNAMIC and it stays in the pool */
    uint64_t print;              /* a small range's contents when copied (geo_print) */
    uint64_t lprint;             /* YW4_REUPLOAD_LOG: the whole range's contents when copied */
    uint32_t flush_seen;         /* YW4_REUPLOAD_LOG: flush_count when copied */
    uint32_t made;               /* copied at least once */
} GeoCopy;
static GeoCopy geo[GEO_SLOTS];
static int reupload_log(void);
static VkBuffer geo_buf;
static VkDeviceMemory geo_mem;
static uint64_t geo_used;   /* in the current half */
static uint32_t geo_count;  /* ranges in the table */
static int geo_half;        /* the half being filled */
static uint64_t geo_retired[2];  /* the last submission that read each half before it was left */
static int geo_on = -1, geo_full;
enum { GEO_MEMO = 1024 };
typedef struct {
    uint64_t addr, size;
    GeoCopy *c;
    uint32_t epoch;  /* geo_epoch when remembered */
} GeoMemo;
static GeoMemo geo_memo[GEO_MEMO];
static uint32_t geo_epoch = 1;

int gpu_vram_geometry(void) {
    if (geo_on < 0) geo_on = !getenv("YW4_VRAM_GEOMETRY") || atoi(getenv("YW4_VRAM_GEOMETRY"));
    return geo_on;
}

/* begin(): the half filled up: go on in the other one, once the submissions that read it have run
 * (they ran long ago: a half lasts minutes, so the wait is almost always none). */
static void geo_reset_if_full(void) {
    if (!geo_full) return;
    geo_retired[geo_half] = submitted;
    geo_half ^= 1;
    int waited = gpu_wait(geo_retired[geo_half], UINT64_MAX);
    memset(geo, 0, sizeof geo);
    geo_epoch++;  /* the memo's pointers (geo_find) are into the emptied table */
    geo_used = 0, geo_full = 0, geo_count = 0;
    fprintf(stderr, "yw4: gpu: geometry arena emptied (now half %d%s)\n", geo_half, waited ? ", waited for the GPU" : "");
}

static GeoCopy *geo_find(uint64_t addr, uint64_t size, int add) {
    uint64_t mix = (addr ^ size * 0x9E3779B97F4A7C15ull) * 0x9E3779B97F4A7C15ull;
    /* A small memo of ranges found lately in front of the 16 MB table: a draw asks for each of its ranges twice
     * (needs_copy, then geometry_at) and the next frame asks for the same ones; the table's slot is a cache miss
     * each time (2026-11-17). Entries are never removed one by one, only all at once (geo_reset_if_full: geo_epoch),
     * so a remembered pointer stays right until then. */
    GeoMemo *mo = &geo_memo[(uint32_t)(mix >> 54) & (GEO_MEMO - 1)];
    if (mo->epoch == geo_epoch && mo->addr == addr && mo->size == size) return mo->c;
    uint32_t h = (uint32_t)(mix >> 32) & (GEO_SLOTS - 1);
    for (uint32_t i = 0; i < 64; i++, h = (h + 1) & (GEO_SLOTS - 1)) {
        GeoCopy *c = &geo[h];
        if (c->size && c->addr == addr && c->size == size) {
            *mo = (GeoMemo){addr, size, c, geo_epoch};
            return c;
        }
        if (!c->size) {
            if (!add) return NULL;
            uint64_t at = (geo_used + 255) & ~255ull;
            if (at + size > GEO_HALF) {
                geo_full = 1;
                return NULL;
            }
            geo_used = at + size;
            *c = (GeoCopy){.addr = addr, .size = size, .at = (uint64_t)geo_half * GEO_HALF + at};
            *mo = (GeoMemo){addr, size, c, geo_epoch};
            if (++geo_count % 8192 == 0)
                fprintf(stderr, "yw4: gpu: geometry table: %u ranges, %" PRIu64 " MiB\n", geo_count, geo_used >> 20);
            return c;
        }
    }
    if (add && !geo_full) {  /* no free slot near: empty the table as if the arena were full (the
                              * table fills first: ~1.5 KB per range in a long session) */
        geo_full = 1;
        fprintf(stderr, "yw4: gpu: geometry table crowded (%u ranges, %" PRIu64 " MiB of the arena used)\n", geo_count,
                geo_used >> 20);
    }
    return NULL;
}

/* Does the range's copy need making (again)? Its pages, checked once a frame. */
static int geo_stale(GeoCopy *c, const NvnPool *p) {
    if (!c->copied_gen) return 1;
    const GpuPool *gp = p->gpu;
    /* a host that can't see the game's writes: the game's flushes say what it wrote. Measured on Windows over two
     * scenes (2026-11-13, YW4_REUPLOAD_LOG): all 31,522 copies made again whose content had changed were of
     * ranges the game had flushed since; the 32 unflushed ones were unchanged. Checked at every use, as flushes
     * come any time (game threads), not once a frame. */
    if (gp->untracked) return flushed_since(p, c->addr, c->size, c->flush_seen);
    if (c->checked_gen == write_gen) return 0;
    for (uint64_t a = (c->addr - p->storage) >> 12, z = (c->addr + c->size - 1 - p->storage) >> 12; a <= z; a++)
        if (gp->page_gen[a] > c->copied_gen) return 1;
    c->checked_gen = write_gen;
    return 0;
}

/* Small ranges are also compared by content (YW4_GEO_PRINT=0: pages only). The pages tell what was written up to
 * the last present, but the game writes a frame's UI quads after it: when its ring of vertex memory comes round
 * to an address that still has a copy, the pages look clean for one more frame and the draw got the quad that
 * was there a lap ago (2026-11-13: the minimap drawn as its icon sheet for one frame, found with the minimap
 * watch, gpu_watch.c). A quad is 160 bytes: reading it costs less than the copy it decides on. */
enum { GEO_SMALL = 1024 };
static uint64_t geo_print(uint64_t addr, uint64_t size) {
    /* 8 bytes a step (it runs for every small range of every draw: byte steps were most of
     * gpu_geometry_needs_copy's time, 2026-11-17); a mix after each word so a change anywhere shows */
    const uint8_t *m = (const uint8_t *)(uintptr_t)addr;
    uint64_t h = 0xcbf29ce484222325ull ^ size, i = 0;
    for (; i + 8 <= size; i += 8) {
        uint64_t v;
        memcpy(&v, m + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 32;
    }
    for (; i < size; i++) h = (h ^ m[i]) * 0x100000001b3ull;
    return h | 1;  /* never 0: 0 is "no print" */
}

static int geo_print_on(void) {
    static int v = -1;
    if (v < 0) v = !getenv("YW4_GEO_PRINT") || atoi(getenv("YW4_GEO_PRINT"));
    return v;
}

/* gpu_draw.c, before rendering: 1 if the range would be copied now (rendering must end first). */
int gpu_geometry_needs_copy(uint64_t addr, uint64_t size) {
    if (!gpu_vram_geometry() || !size) return 0;
    NvnPool *p = pool_of(addr);
    if (!p || addr + size > p->storage + p->size) return 0;
    GeoCopy *c = geo_find(addr, size, 1);
    if (!c || c->copies >= GEO_DYNAMIC) return 0;
    if (geo_stale(c, p)) return 1;
    if (size > GEO_SMALL || !c->print || !geo_print_on() || geo_print(addr, size) == c->print) return 0;
    static uint64_t missed;  /* rewritten, and its pages don't say so yet */
    if (missed++ < 8 || missed % 1000 == 0)
        fprintf(stderr, "yw4: gpu: frame %" PRIu64 ": geometry range %#" PRIx64 " (%" PRIu64 " bytes) was rewritten since its copy"
                        " and its pages don't show it yet: copied again (%" PRIu64 " so far)\n", present_count + 1, addr, size, missed);
    if (missed <= 64) yw4_event("geometry_missed", present_count + 1, "\"addr\":%" PRIu64 ",\"size\":%" PRIu64, addr, size);
    if (++c->copies >= GEO_DYNAMIC) return 0;  /* it keeps changing: read from the pool from now on, as the others */
    c->copied_gen = 0;  /* stale, also for gpu_geometry_copy's own asking */
    return 1;
}

/* gpu_draw.c, outside rendering: makes the range's copy if it needs one. */
void gpu_geometry_copy(VkCommandBuffer cb, uint64_t addr, uint64_t size) {
    if (!gpu_geometry_needs_copy(addr, size)) return;
    if (!geo_buf) {
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = GEO_ARENA,
                                  .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                           VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
        CHECK(vkCreateBuffer(vk.device, &bci, NULL, &geo_buf));
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(vk.device, geo_buf, &mr);
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                    .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        CHECK(vkAllocateMemory(vk.device, &mai, NULL, &geo_mem));
        CHECK(vkBindBufferMemory(vk.device, geo_buf, geo_mem, 0));
        fprintf(stderr, "yw4: gpu: geometry in video memory (%u MiB arena)\n", GEO_ARENA >> 20);
    }
    NvnPool *p = pool_of(addr);
    GeoCopy *c = geo_find(addr, size, 0);
    if (!c) return;
    VkBufferCopy bc = {.srcOffset = addr - p->storage, .dstOffset = c->at, .size = size};
    uint32_t flushes = __atomic_load_n(&flush_count, __ATOMIC_RELAXED);  /* before the copy's reading is recorded */
    host_crumb("geometry copy", addr, size);
    VkBuffer src = ((GpuPool *)p->gpu)->buf;
    if (copy_geometry_on() || !src) {  /* through staging memory: the GPU doesn't read the game's memory (0091) */
        VkBuffer sb;
        VkDeviceSize so;
        int64_t t0 = host_now_ns();
        memcpy(gpu_stage(size, &sb, &so), (const void *)(uintptr_t)addr, (size_t)size);
        src = sb, bc.srcOffset = so;
        /* a frame that copied a lot: how much, and how long it took (loading bursts: the world, a new area) */
        static uint64_t frame, bytes, ranges;
        static int64_t ns;
        if (frame != present_count) {
            if (bytes >= 8u << 20)
                fprintf(stderr, "yw4: gpu: frame %" PRIu64 ": %.1f MiB of geometry copied in %" PRIu64 " ranges, %.1f ms\n", frame,
                        (double)bytes / 1048576, ranges, (double)ns / 1e6);
            frame = present_count, bytes = ranges = 0, ns = 0;
        }
        bytes += size, ranges++, ns += host_now_ns() - t0;
    }
    vkCmdCopyBuffer(cb, src, geo_buf, 1, &bc);
    if (reupload_log()) {  /* a copy made again: did the content change, and did the game flush it? */
        uint64_t print = geo_print(addr, size);
        if (c->made)
            fprintf(stderr, "yw4: regeo: frame %" PRIu64 " addr %#" PRIx64 " bytes %" PRIu64 " copies %u content %s flushed %s%s\n",
                    present_count + 1, addr, size, c->copies, print == c->lprint ? "same" : "changed",
                    flushed_since(p, addr, size, c->flush_seen) ? "yes" : "no",
                    print != c->lprint && !flushed_since(p, addr, size, c->flush_seen) ? " untracked rule MISSED" : "");
        c->lprint = print, c->made = 1;
    }
    c->flush_seen = flushes;  /* flushes after this make it stale */
    if (c->copied_gen && ++c->copies == GEO_DYNAMIC) {
        static int logged;
        if (logged++ < 8)
            fprintf(stderr, "yw4: gpu: geometry range %#" PRIx64 " (%" PRIu64 " bytes) rewritten %d times: left in system memory\n",
                    addr, size, GEO_DYNAMIC);
    }
    c->copied_gen = c->checked_gen = write_gen;
    c->print = size <= GEO_SMALL ? geo_print(addr, size) : 0;
}

/* The range's copy in video memory if it has a current one, else 0. */
static int geometry_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (!gpu_vram_geometry() || !geo_buf) return 0;
    GeoCopy *c = geo_find(addr, size, 0);
    if (!c || !c->copied_gen || c->copies >= GEO_DYNAMIC) return 0;
    const NvnPool *p = pool_of(addr);
    if (p && ((GpuPool *)p->gpu)->untracked ? flushed_since(p, addr, size, c->flush_seen) : c->checked_gen != write_gen)
        return 0;
    *buf = geo_buf, *off = c->at;
    return 1;
}

int gpu_geometry_arena_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    return geometry_at(addr, size, buf, off);
}

/* A range with no current copy in video memory (what the game rewrites every frame: UI quads, effects): with
 * YW4_COPY_DYNAMIC the bytes the draw reads are copied into the copy ring when it is translated, so the GPU never
 * reads the game's memory and can't see it half rewritten (decision 0091 step 4). */
int gpu_geometry_other(uint64_t addr, uint64_t size, uint64_t needed, VkBuffer *buf, VkDeviceSize *off) {
    if (needed > size) needed = size;
    if (!copy_dynamic_on()) return gpu_buffer_at(addr, size, buf, off);
    if (!needed || !gpu_pool_has(addr, needed)) return 0;
    void *p = gpu_copy_or_stage(needed, 16, buf, off);
    gpu_stream_copy(p, (const void *)(uintptr_t)addr, (size_t)needed);
    static uint64_t bytes, ranges, first;
    bytes += needed, ranges++;
    if (!first) first = present_count;
    if (present_count - first >= 600) {
        fprintf(stderr, "yw4: gpu: vertex and index data copied: %.1f KiB in %.0f ranges a frame\n",
                (double)bytes / 1024 / (double)(present_count - first), (double)ranges / (double)(present_count - first));
        bytes = ranges = 0, first = present_count;
    }
    return 1;
}

int gpu_geometry_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    return geometry_at(addr, size, buf, off) || gpu_geometry_other(addr, size, size, buf, off);
}

/* 1 if gpu_geometry_at would use the range's copy in video memory (YW4_COPY_MEASURE; nothing changes) */
int gpu_geometry_in_vram(uint64_t addr, uint64_t size) {
    VkBuffer buf;
    VkDeviceSize off;
    return geometry_at(addr, size, &buf, &off);
}

int gpu_buffer_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    for (int i = 0; i < npools; i++) {
        const NvnPool *p = pools[i];
        if (addr >= p->storage && addr + size <= p->storage + p->size) {
            const GpuPool *gp = p->gpu;
            if (!gp->buf) return small_at(p, addr, size, buf, off);
            *buf = gp->buf;
            *off = addr - p->storage;
            return 1;
        }
    }
    return 0;
}

int gpu_pool_has(uint64_t addr, uint64_t size) {
    if (addr >= pool_hit_lo && addr + size <= pool_hit_hi) return 1;
    for (int i = 0; i < npools; i++)
        if (addr >= pools[i]->storage && addr + size <= pools[i]->storage + pools[i]->size) {
            pool_hit_lo = pools[i]->storage, pool_hit_hi = pools[i]->storage + pools[i]->size;
            return 1;
        }
    return 0;
}

/* ================================================================== formats */

/* Format 0x35 is NVN_FORMAT_DEPTH24_STENCIL8. AMD GPUs do not support 24-bit depth attachments;
 * fall back to D32_SFLOAT_S8_UINT so depth testing and writes work. YW4_FORCE_D32S8=1 forces it for tests. */
static VkFormat d24s8_format(void) {
    static VkFormat fmt = VK_FORMAT_UNDEFINED;
    if (fmt != VK_FORMAT_UNDEFINED) return fmt;
    if (!vk.gpu) return VK_FORMAT_D24_UNORM_S8_UINT;
    VkFormatProperties fp = {0};
    vkGetPhysicalDeviceFormatProperties(vk.gpu, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
    VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((fp.optimalTilingFeatures & needed) == needed && !getenv("YW4_FORCE_D32S8")) {
        fmt = VK_FORMAT_D24_UNORM_S8_UINT;
    } else {
        fmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
        fprintf(stderr, "yw4: gpu: depth format 0x35 (D24S8) mapped to D32S8%s\n",
                getenv("YW4_FORCE_D32S8") ? " (forced by YW4_FORCE_D32S8)" : " (D24S8 attachment not supported by GPU)");
    }
    return fmt;
}

VkFormat gpu_format(uint32_t f) {
    switch (f) {
    case 0x01: return VK_FORMAT_R8_UNORM;
    case 0x02: return VK_FORMAT_R8_SNORM;
    case 0x03: return VK_FORMAT_R8_UINT;
    case 0x04: return VK_FORMAT_R8_SINT;
    case 0x05: return VK_FORMAT_R16_SFLOAT;
    case 0x06: return VK_FORMAT_R16_UNORM;
    case 0x07: return VK_FORMAT_R16_SNORM;
    case 0x08: return VK_FORMAT_R16_UINT;
    case 0x09: return VK_FORMAT_R16_SINT;
    case 0x0A: return VK_FORMAT_R32_SFLOAT;
    case 0x0B: return VK_FORMAT_R32_UINT;
    case 0x0C: return VK_FORMAT_R32_SINT;
    case 0x0D: return VK_FORMAT_R8G8_UNORM;
    case 0x0E: return VK_FORMAT_R8G8_SNORM;
    case 0x0F: return VK_FORMAT_R8G8_UINT;
    case 0x10: return VK_FORMAT_R8G8_SINT;
    case 0x11: return VK_FORMAT_R16G16_SFLOAT;
    case 0x12: return VK_FORMAT_R16G16_UNORM;
    case 0x13: return VK_FORMAT_R16G16_SNORM;
    case 0x14: return VK_FORMAT_R16G16_UINT;
    case 0x15: return VK_FORMAT_R16G16_SINT;
    case 0x16: return VK_FORMAT_R32G32_SFLOAT;
    case 0x17: return VK_FORMAT_R32G32_UINT;
    case 0x18: return VK_FORMAT_R32G32_SINT;
    case 0x25: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x26: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x27: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x28: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x29: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x2A: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x2B: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x2C: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x2D: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x2E: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x2F: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x30: return VK_FORMAT_R32G32B32A32_SINT;
    case 0x31: return VK_FORMAT_S8_UINT;
    case 0x32: return VK_FORMAT_D16_UNORM;
    case 0x33: return VK_FORMAT_D32_SFLOAT;  /* DEPTH24 */
    case 0x34: return VK_FORMAT_D32_SFLOAT;
    case 0x35: return d24s8_format();
    case 0x36: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    case 0x38: return VK_FORMAT_R8G8B8A8_SRGB;
    case 0x3C: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x3E: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
    case 0x3F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 0x41: case 0x42: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 0x43: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 0x44: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 0x45: case 0x46: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case 0x47: return VK_FORMAT_BC2_SRGB_BLOCK;
    case 0x48: return VK_FORMAT_BC3_SRGB_BLOCK;
    case 0x49: return VK_FORMAT_BC4_UNORM_BLOCK;
    case 0x4A: return VK_FORMAT_BC4_SNORM_BLOCK;
    case 0x4B: return VK_FORMAT_BC5_UNORM_BLOCK;
    case 0x4C: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 0x4D: return VK_FORMAT_BC7_UNORM_BLOCK;
    case 0x4E: return VK_FORMAT_BC7_SRGB_BLOCK;
    case 0x4F: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case 0x50: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    /* RGBX / BGRX: alpha unused, reads as 1 (gpu_format_alpha_one) */
    case 0x37: return VK_FORMAT_R8G8B8A8_SRGB;
    case 0x6D: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x71: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x76: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x98: return VK_FORMAT_B8G8R8A8_UNORM;
    case 0x9A: return VK_FORMAT_B8G8R8A8_SRGB;
    case 0x99: return VK_FORMAT_B8G8R8A8_UNORM;
    case 0x9B: return VK_FORMAT_B8G8R8A8_SRGB;
    default: return VK_FORMAT_UNDEFINED;
    }
}

int gpu_format_alpha_one(uint32_t f) {
    return f == 0x37 || f == 0x6D || f == 0x71 || f == 0x76 || f == 0x98 || f == 0x9A;
}

static VkImageAspectFlags aspect_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

/* ================================================================== images */

/* Copies t's texels from the game's memory into its image: every level and layer. */
static void upload_texels(VkCommandBuffer cb, NvnTexture *t, GpuImage *g);

/* ---- textures de-tiled on the GPU (runtime/shaders/detile.comp; YW4_GPU_DETILE=0: on the CPU, tegra.c):
 * the GPU reads a level's block-linear bytes straight from the game's pool (imported as a buffer) and writes
 * its rows in order into a ring in video memory, copied into the image after. An area's few hundred new
 * textures took the CPU ~70 ms at once even with tegra.c's GOB rows (2026-11-02). Levels whose rows aren't
 * whole 16-byte pieces (the smallest mips) stay on the CPU. */
/* 256 MiB: an area's 380 textures are ~130 MiB in one submission, where the ring can't go round; 64 MiB left
 * 47-91 MiB of them to the CPU. Video memory at the owner's 4K 21:9 settings peaked at 3.8 of 7.2 GB
 * (2026-11-02, the vram log). */
enum { DETILE_RING = 256u << 20 };
static VkBuffer detile_ring;
static VkDeviceMemory detile_ring_mem;
static VkDeviceSize detile_head;
static uint64_t detile_last_seq;  /* the last submission that used the ring */
static VkPipeline detile_pipe;
static VkPipelineLayout detile_layout;
static VkDescriptorSetLayout detile_set_layout;
static VkDeviceSize detile_align;  /* storage buffer offsets */
static int detile_state = -1;      /* -1 not tried, 0 off, 1 ready */

typedef struct {
    uint32_t src_base, dst_base, row16, rows, slices, width_gobs, bh, bd, block_rows;
} DetileLevel;

static int detile_ready(void) {
    if (detile_state >= 0) return detile_state;
    detile_state = 0;
    if ((getenv("YW4_GPU_DETILE") && !atoi(getenv("YW4_GPU_DETILE"))) || getenv("YW4_DUMP_UPLOAD")) return 0;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk.gpu, &props);
    detile_align = props.limits.minStorageBufferOffsetAlignment;
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                           .pBindings = b};
    CHECK(vkCreateDescriptorSetLayout(vk.device, &sci, NULL, &detile_set_layout));
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(DetileLevel)};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &detile_set_layout, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pr};
    CHECK(vkCreatePipelineLayout(vk.device, &lci, NULL, &detile_layout));
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = gpu_native_shader("detile.comp"), .pName = "main"},
        .layout = detile_layout};
    CHECK(vkCreateComputePipelines(vk.device, gpu_pcache(), 1, &ci, NULL, &detile_pipe));
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = DETILE_RING,
                              .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(vk.device, &bci, NULL, &detile_ring));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(vk.device, detile_ring, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CHECK(vkAllocateMemory(vk.device, &mai, NULL, &detile_ring_mem));
    CHECK(vkBindBufferMemory(vk.device, detile_ring, detile_ring_mem, 0));
    fprintf(stderr, "yw4: gpu: textures de-tiled on the GPU (%u MiB ring)\n", DETILE_RING >> 20);
    return detile_state = 1;
}

/* Room for `size` bytes in the ring for the current submission; UINT64_MAX if there is none now (the CPU
 * de-tiles then). It goes round only once the GPU has run the last submission that used it: waiting for that
 * in a loading burst cost 83 ms in one frame (2026-11-02). */
static long detile_busy, detile_busy_bytes;  /* textures that found no room: the stall report's */

static VkDeviceSize detile_room(VkDeviceSize size) {
    if (size > DETILE_RING || (detile_head + size > DETILE_RING && completed() < detile_last_seq)) {
        detile_busy++, detile_busy_bytes += (long)size;
        return UINT64_MAX;
    }
    if (detile_head + size > DETILE_RING) detile_head = 0;
    VkDeviceSize at = detile_head;
    detile_head = (at + size + 255) & ~(VkDeviceSize)255;
    detile_last_seq = cur->seq;
    return at;
}

/* Records the GPU de-tiling and the copies into g of the levels of t it can take; the levels done, as a mask
 * (the rest are the CPU's). Outside rendering. */
static uint32_t detile(VkCommandBuffer cb, NvnTexture *t, GpuImage *g) {
    const TexLayout *L = &t->layout;
    const FormatInfo *f = L->fmt;
    if (!detile_ready() || !f || !f->bpb || 16 % f->bpb) return 0;
    NvnPool *p = pool_of(t->addr);
    uint64_t span = tegra_total_size(L);
    if (!p || !p->gpu || t->addr + span > p->storage + p->size) return 0;
    uint64_t start = t->addr - p->storage, layer_size = tegra_layer_size(L);
    uint32_t mask = 0;
    VkDeviceSize size = 0;
    for (uint32_t l = 0; l < g->levels && l < 16; l++) {
        LevelLayout lv = tegra_level(L, l);
        uint64_t row = (uint64_t)lv.wb * f->bpb;
        int aligned = (start + lv.offset) % 16 == 0 && (g->layers < 2 || layer_size % 16 == 0);
        if (row % 16 || !aligned) continue;
        mask |= 1u << l;
        size += row * lv.hb * lv.d * g->layers;
    }
    if (!mask) return 0;
    VkDeviceSize at = detile_room(size);
    if (at == UINT64_MAX) return 0;
    uint64_t align = detile_align > 16 ? detile_align : 16;  /* both powers of two */
    uint64_t bound = start / align * align;  /* the source binding starts here, on a 16-byte piece */
    VkDescriptorSet set = gpu_alloc_set(detile_set_layout);
    VkDescriptorBufferInfo bi[2] = {{((GpuPool *)p->gpu)->buf, bound, start + span - bound},
                                    {detile_ring, 0, DETILE_RING}};
    if (copy_detile_on() || !bi[0].buffer) {  /* the texture's bytes through staging memory (decision 0091) */
        VkDeviceSize so;
        memcpy(gpu_stage(bi[0].range, &bi[0].buffer, &so), (const void *)(uintptr_t)(p->storage + bound),
               (size_t)bi[0].range);
        bi[0].offset = so;  /* a multiple of 768, so of the storage buffer offset alignment (at most 256) */
    }
    VkWriteDescriptorSet w[2];
    for (int i = 0; i < 2; i++)
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = (uint32_t)i,
                                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                      .pBufferInfo = &bi[i]};
    vkUpdateDescriptorSets(vk.device, 2, w, 0, NULL);
    full_barrier(cb);  /* earlier work on the ring and the image */
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, detile_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, detile_layout, 0, 1, &set, 0, NULL);
    VkBufferImageCopy copies[16];
    uint32_t ncopies = 0;
    VkDeviceSize off = at;
    for (uint32_t l = 0; l < g->levels && l < 16; l++) {
        if (!(mask >> l & 1)) continue;
        LevelLayout lv = tegra_level(L, l);
        uint32_t row = lv.wb * f->bpb;
        VkDeviceSize layer_bytes = (VkDeviceSize)row * lv.hb * lv.d;
        for (uint32_t k = 0; k < g->layers; k++) {
            DetileLevel pc = {.src_base = (uint32_t)((start + k * layer_size + lv.offset - bound) / 16),
                              .dst_base = (uint32_t)((off + k * layer_bytes) / 16), .row16 = row / 16, .rows = lv.hb,
                              .slices = lv.d, .width_gobs = (row + 63) / 64, .bh = lv.block_height_log2,
                              .bd = lv.block_depth_log2,
                              .block_rows = (lv.hb + (8u << lv.block_height_log2) - 1) / (8u << lv.block_height_log2)};
            uint64_t groups = ((uint64_t)pc.row16 * pc.rows * pc.slices + 63) / 64;
            uint32_t gx = groups < 65535 ? (uint32_t)groups : 65535, gy = (uint32_t)((groups + gx - 1) / gx);
            vkCmdPushConstants(cb, detile_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            vkCmdDispatch(cb, gx, gy, 1);
        }
        copies[ncopies++] = (VkBufferImageCopy){
            .bufferOffset = off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, g->layers},
            .imageExtent = {lv.w, lv.h, lv.d}};
        off += layer_bytes * g->layers;
    }
    full_barrier(cb);
    vkCmdCopyBufferToImage(cb, detile_ring, g->image, VK_IMAGE_LAYOUT_GENERAL, ncopies, copies);
    full_barrier(cb);
    /* YW4_DETILE_CHECK=1: the GPU's bytes copied out, and the CPU's for the same levels, for begin() to compare */
    static int check = -1;
    if (check < 0) check = getenv("YW4_DETILE_CHECK") && atoi(getenv("YW4_DETILE_CHECK"));
    if (check && cur->nchecks < 64) {
        VkBuffer gb, cbuf;
        VkDeviceSize gbase, cbase;
        uint8_t *gpu = staging(size, &gb, &gbase), *cpu = staging(size, &cbuf, &cbase);
        VkBufferCopy bc = {at, gbase, size};
        vkCmdCopyBuffer(cb, detile_ring, gb, 1, &bc);
        full_barrier(cb);
        VkDeviceSize o = 0;
        for (uint32_t l = 0; l < g->levels && l < 16; l++) {
            if (!(mask >> l & 1)) continue;
            LevelLayout lv = tegra_level(L, l);
            VkDeviceSize layer_bytes = (VkDeviceSize)lv.wb * f->bpb * lv.hb * lv.d;
            for (uint32_t k = 0; k < g->layers; k++)
                tegra_read_region(L, (const uint8_t *)(uintptr_t)t->addr, l, k, 0, 0, 0, lv.w, lv.h, lv.d,
                                  cpu + o + k * layer_bytes);
            o += layer_bytes * g->layers;
        }
        cur->checks[cur->nchecks].gpu = gpu, cur->checks[cur->nchecks].cpu = cpu, cur->checks[cur->nchecks].n = size;
        cur->nchecks++;
    }
    return mask;
}

/* YW4_REUPLOAD_LOG=1 (diagnostic): a line for every upload of a texture that already had its image: what made it
 * due (WriteTexels, or its pages written), whether this texture object was used before, how many frames ago the
 * image was last uploaded, and whether the storage's content differs from what was uploaded then. To learn which
 * textures the game rewrites without telling NVN (the hosts that can't track page writes need to know). */
static int reupload_log(void) {
    static int on = -1;
    if (on < 0) on = getenv("YW4_REUPLOAD_LOG") && atoi(getenv("YW4_REUPLOAD_LOG"));
    return on;
}

static uint64_t storage_print(const NvnTexture *t) {
    uint64_t n = tegra_total_size(&t->layout) / 8, h = 0xcbf29ce484222325ull;
    const uint64_t *m = (const uint64_t *)(uintptr_t)t->addr;
    for (uint64_t i = 0; i < n; i++) h = (h ^ m[i]) * 0x100000001b3ull;
    return h | 1;
}

static void upload(VkCommandBuffer cb, NvnTexture *t, GpuImage *g) {
    int64_t t0 = host_now_ns();
    if (reupload_log() && t->addr && !(t->pool_flags & POOL_CPU_NO_ACCESS) && g->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        uint64_t print = storage_print(t);
        /* "untracked rule MISSED": the content changed and none of the untracked rule's events say so (a WriteTexels
         * on Windows shows here too: tracked pools don't note them) */
        int missed = print != g->print && t->reg_gen <= g->reg_gen && !movie_plane(t);
        if (g->print)
            fprintf(stderr, "yw4: reupload: frame %" PRIu64 " addr %#" PRIx64 " %ux%u depth %u layers %u levels %u format %#x bytes %" PRIu64
                            " cause %s object %s age %" PRIu64 " content %s%s flushed %s\n",
                    present_count + 1, t->addr, t->layout.width, t->layout.height, t->layout.depth, t->layout.layers,
                    t->layout.levels, t->format, (uint64_t)tegra_total_size(&t->layout),
                    t->cpu_written ? "writetexels" : "pages", t->reg_gen > g->reg_gen ? "new" : "used",
                    present_count - g->uploaded_frame, print == g->print ? "same" : "changed",
                    missed ? " untracked rule MISSED" : "",
                    flushed_since(pool_of(t->addr), t->addr, tegra_total_size(&t->layout), g->flush_seen) ? "yes" : "no");
        g->print = print, g->flush_seen = __atomic_load_n(&flush_count, __ATOMIC_RELAXED);
    }
    if (t->reg_gen > g->reg_gen) g->reg_gen = t->reg_gen;
    if (t->addr && movie_plane(t)) g->sample = storage_sample(t);
    if (t->addr && g->aspect == VK_IMAGE_ASPECT_COLOR_BIT)  /* the PS icon sheet's Create icon (bindings.c) */
        bindings_patch_sheet(&t->layout, t->format, (uint8_t *)(uintptr_t)t->addr);
    upload_texels(cb, t, g);
    gpu_stall_add(STALL_UPLOAD, host_now_ns() - t0);
}

/* a picture of ours (gpu_hd.c): blocks of 16 bytes, its levels one after the other */
static void hd_upload(VkCommandBuffer cb, GpuImage *g) {
    g->upload_gen = g->checked_gen = write_gen;
    g->uploaded_frame = present_count;
    VkBuffer buf;
    VkDeviceSize base, off = 0;
    memcpy(staging(g->hd->size, &buf, &base), g->hd->data, g->hd->size);
    VkBufferImageCopy copies[16];
    for (uint32_t l = 0; l < g->levels; l++) {
        uint32_t w = g->width >> l, h = g->height >> l;
        copies[l] = (VkBufferImageCopy){.bufferOffset = base + off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1},
                                        .imageExtent = {w, h, 1}};
        off += (VkDeviceSize)(w / 4) * (h / 4) * 16;
    }
    full_barrier(cb);
    vkCmdCopyBufferToImage(cb, buf, g->image, VK_IMAGE_LAYOUT_GENERAL, g->levels, copies);
    full_barrier(cb);
}

static void upload_texels(VkCommandBuffer cb, NvnTexture *t, GpuImage *g) {
    gpu_passes_note(2);
    if (g->hd) {
        hd_upload(cb, g);
        return;
    }
    const TexLayout *L = &t->layout;
    const FormatInfo *f = L->fmt;
    if (g->aspect != VK_IMAGE_ASPECT_COLOR_BIT) return;  /* depth/stencil: rendered, not loaded */
    g->upload_gen = g->checked_gen = write_gen;
    g->uploaded_frame = present_count;
    uint32_t on_gpu = detile(cb, t, g);  /* the levels the GPU has done; the rest here */
    VkDeviceSize total = 0;
    for (uint32_t l = 0; l < g->levels; l++) {
        if (l < 16 && on_gpu >> l & 1) continue;
        LevelLayout lv = tegra_level(L, l);
        total += (VkDeviceSize)lv.wb * lv.hb * lv.d * f->bpb * g->layers;
    }
    if (!total) return;
    VkBuffer buf;
    VkDeviceSize base;
    uint8_t *dst = staging(total, &buf, &base);
    VkBufferImageCopy copies[16];
    uint32_t ncopies = 0;
    VkDeviceSize off = 0;
    for (uint32_t l = 0; l < g->levels && l < 16; l++) {
        if (on_gpu >> l & 1) continue;
        LevelLayout lv = tegra_level(L, l);
        VkDeviceSize layer_bytes = (VkDeviceSize)lv.wb * lv.hb * lv.d * f->bpb;
        for (uint32_t k = 0; k < g->layers; k++)
            tegra_read_region(L, (const uint8_t *)(uintptr_t)t->addr, l, k, 0, 0, 0, lv.w, lv.h, lv.d,
                              dst + off + k * layer_bytes);
        copies[ncopies++] = (VkBufferImageCopy){
            .bufferOffset = base + off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, g->layers},
            .imageExtent = {lv.w, lv.h, lv.d}};
        off += layer_bytes * g->layers;
    }
    /* YW4_DUMP_UPLOAD=<w>x<h>: write level 0 of uploads of that size to work/dump/ (raw texels) */
    static const char *dump = (const char *)1;
    if (dump == (const char *)1) dump = getenv("YW4_DUMP_UPLOAD");
    char want[32];
    snprintf(want, sizeof want, "%ux%u", g->width, g->height);
    static int n;  /* ... the first 8 from frame YW4_DUMP_AT (default 0) on */
    static uint64_t dump_at = UINT64_MAX;
    if (dump_at == UINT64_MAX) dump_at = getenv("YW4_DUMP_AT") ? strtoull(getenv("YW4_DUMP_AT"), NULL, 10) : 0;
    if (dump && !strcmp(dump, want) && n < 8 && present_count >= dump_at) {
        char path[128];
        snprintf(path, sizeof path, "work/dump/tex_%" PRIx64 "_%03d_fmt%x.raw", t->addr, n++, t->format);
        FILE *fp = fopen(path, "wb");
        if (fp) {
            LevelLayout lv = tegra_level(L, 0);
            fwrite(dst, 1, (size_t)lv.wb * lv.hb * f->bpb, fp);
            fclose(fp);
            fprintf(stderr, "yw4: gpu: dumped %s\n", path);
        }
        /* ... and the swizzled bytes as they are in the game's memory, with the layout used */
        snprintf(path, sizeof path, "work/dump/tex_%" PRIx64 "_%03d_fmt%x_bh%u.tegra", t->addr, n - 1, t->format,
                 L->block_height_log2);
        if ((fp = fopen(path, "wb"))) {
            fwrite((const void *)(uintptr_t)t->addr, 1, (size_t)tegra_total_size(L), fp);
            fclose(fp);
        }
    }
    full_barrier(cb);
    vkCmdCopyBufferToImage(cb, buf, g->image, VK_IMAGE_LAYOUT_GENERAL, ncopies, copies);
    full_barrier(cb);
}

uint64_t gpu_frames(void) { return present_count; }

/* YW4_GPU_REUPLOAD=1 (diagnostic): upload every CPU-visible texture again once per frame,
 * to find textures whose data the game writes without telling NVN. Slow. */
static int reupload(void) {
    static int on = -1;
    if (on < 0) on = getenv("YW4_GPU_REUPLOAD") && atoi(getenv("YW4_GPU_REUPLOAD"));
    return on;
}

static int reupload_due(const NvnTexture *t, GpuImage *g) {
    if (reupload()) return g && t->addr && !(t->pool_flags & POOL_CPU_NO_ACCESS) && g->uploaded_frame != present_count;
    return cpu_changed(t, g);
}

/* ---- images by description (ImageKey): texture objects come and go, the memory stays */

enum { IMAGE_BUCKETS = 4096 };
static GpuImage *images[IMAGE_BUCKETS];

/* Shadow quality: the shadow maps (depth, 1024 x 1024, 3 layers: one per cascade; rendered by
 * the GPU only) made 2048 or 4096 instead. 4096 by default (the owner's pick, with PCSS x2);
 * YW4_SHADOW_RES=1024/2048/4096 sets it at start, the settings panel (F1) while playing. The size is part of the image key, so after a switch the next frame's draws and
 * samples use an image of the new size (the old one is freed with other unused images). Draws
 * into it get their viewport and scissor scaled (gpu_dynamic_state); the shaders reading it
 * sample in 0..1 coordinates, with their filter spread scaled to match (gpu_draw.c). */
static int shadow_res = -1;

int gpu_shadow_res(void) {
    int r = __atomic_load_n(&shadow_res, __ATOMIC_ACQUIRE);
    if (r < 0) {
        const char *e = getenv("YW4_SHADOW_RES");
        int v = e ? atoi(e) : 4096;
        r = v == 1024 || v == 2048 ? v : 4096;
        __atomic_store_n(&shadow_res, r, __ATOMIC_RELEASE);
    }
    return r;
}

void gpu_shadow_res_cycle(void) {
    int r = gpu_shadow_res();
    r = r == 1024 ? 2048 : r == 2048 ? 4096 : 1024;
    __atomic_store_n(&shadow_res, r, __ATOMIC_RELEASE);
    fprintf(stderr, "yw4: gpu: shadow maps %dx%d\n", r, r);
}

/* Resolution of the 3D view (docs/frame.md, "What depends on the screen size"): the game renders the
 * scene, and the UI over it, into 1600x900 targets and smaller copies (1/2, 1/3, 1/4, 1/8, ~1/13),
 * then copies the result into the 1920x1080 window image by sampling. These targets are made
 * height / 900 times the size: 540 or 720 (smaller, for weak PCs: the UI too, so text gets soft; #40, 2026-12-05:
 * on a 780M in town 720 took 14% less GPU time and 540 34%, about 4.3 ms of the 9.3 not depending on the size),
 * 900 (the game's), 1080, 1440 or 2160. The shaders read them in 0..1
 * coordinates, so they follow; draws into them get their viewport and scissor scaled
 * (gpu_dynamic_state). YW4_RES=<height> at start, the settings panel (F1) while playing. */
static int res_height = -1, res_used = -1;  /* the choice, and what the images are made at (gpu_sizes_settle) */

int gpu_res_choice(void) {
    int r = __atomic_load_n(&res_height, __ATOMIC_ACQUIRE);
    if (r < 0) {
        const char *e = getenv("YW4_RES");
        int v = e ? atoi(e) : 900;
        r = v == 540 || v == 720 || v == 1080 || v == 1440 || v == 2160 ? v : 900;
        __atomic_store_n(&res_height, r, __ATOMIC_RELEASE);
    }
    return r;
}

int gpu_res_height(void) {
    int r = __atomic_load_n(&res_used, __ATOMIC_ACQUIRE);
    if (r < 0) __atomic_store_n(&res_used, r = gpu_res_choice(), __ATOMIC_RELEASE);
    return r;
}

void gpu_res_cycle(void) {
    int r = gpu_res_choice();
    r = r == 540 ? 720 : r == 720 ? 900 : r == 900 ? 1080 : r == 1080 ? 1440 : r == 1440 ? 2160 : 540;
    __atomic_store_n(&res_height, r, __ATOMIC_RELEASE);
    fprintf(stderr, "yw4: gpu: 3D view %dx%d\n", r * 16 / 9, r);
}

/* Upscaling (decision 0039): the screen-sized targets of the 3D get the render height, output / ratio; the
 * window images (presented) and, from the anti-aliasing point to the present, the scene image the UI is drawn
 * into get the output height. The anti-aliasing point (gpu_aa.c) makes the full-size picture: FSR when that is
 * the anti-aliasing, else the chosen anti-aliasing at the render size and a plain stretch. */
static int upscale_mode = -1, upscale_used = -1;  /* the choice, and the one the images are made for */
static const float upscale_ratio[4] = {1.0f, 1.5f, 1.7f, 2.0f};
static uint64_t upscaled_scene, upscaled_depth;  /* the scene's colour and depth images' addresses while they
                                                  * name output-sized images (GPU thread) */
/* ... and the other full-size images drawn into after the anti-aliasing point (gpu_upscale_also): the game
 * copies the finished scene into a second image, draws most of the UI there and copies that one into the
 * window's image. They stay output-sized across frames (not only until the present): the game also keeps a
 * still of the finished picture in such an image (pause menu, battle transitions and results, the capsule
 * scene) and reads it for many frames without drawing into it; named only for the frame it was drawn in, the
 * later reads got the render-sized image under the same address, never drawn into: a black still (issue #10,
 * 2026-11-15). An image drawn into before the anti-aliasing point (a 3D target: the engine reuses addresses)
 * or that becomes the scene leaves the list (gpu_upscale_drop); so does all of it when upscaling is off. */
enum { UPSCALED_MORE = 8 };
static uint64_t upscaled_more[UPSCALED_MORE];
static unsigned upscaled_more_next;  /* the slot a new one takes when all are used (the oldest) */

int gpu_upscale_setting(void) {
    int m = __atomic_load_n(&upscale_mode, __ATOMIC_ACQUIRE);
    if (m < 0) {
        const char *e = getenv("YW4_UPSCALE");
        m = e ? atoi(e) : 0;
        if (m < 0 || m > 3) m = 0;
        __atomic_store_n(&upscale_mode, m, __ATOMIC_RELEASE);
    }
    return m;
}

/* Upscaling needs FSR to rebuild the detail; without it the choice is kept but not used (owner, 2026-10-29) */
int gpu_upscale(void) {  /* FSR or DLSS */
    int m = __atomic_load_n(&upscale_used, __ATOMIC_ACQUIRE);
    if (m < 0) __atomic_store_n(&upscale_used, m = gpu_upscale_setting(), __ATOMIC_RELEASE);
    return gpu_aa() >= 4 ? m : 0;
}

/* The size settings (resolution, upscaling, aspect ratio) as the panel shows them change at once, but the images
 * follow only once the choice has rested SETTLE_FRAMES: stepping through upscaling modes made every mode's set of
 * screen-sized targets and its FSR or DLSS context in turn, at 4K 21:9 several hundred MB each, and the owner's
 * device-lost crash came right after such a run (Quality, Balanced, Performance, Off in a row with video memory
 * already high, 2026-11-09). gpu_present, every frame. */
enum { SETTLE_FRAMES = 15 };
static void picture_log(void);

void gpu_sizes_settle(uint64_t frame) {
    static int last = -1;
    static uint64_t since;
    picture_log();
    int choice = gpu_res_choice() << 8 | gpu_upscale_setting() << 4 | gpu_wide_choice();
    int used = gpu_res_height() << 8 | __atomic_load_n(&upscale_used, __ATOMIC_ACQUIRE) << 4 | gpu_wide();
    if (choice != last) last = choice, since = frame;
    if (choice == used || frame < since + SETTLE_FRAMES) return;
    __atomic_store_n(&res_used, gpu_res_choice(), __ATOMIC_RELEASE);
    __atomic_store_n(&upscale_used, gpu_upscale_setting(), __ATOMIC_RELEASE);
    gpu_wide_settle();
    fprintf(stderr, "yw4: gpu: sizes now %d lines, upscaling %d, aspect ratio %d (the choice rested %d frames)\n",
            gpu_res_height(), gpu_upscale_setting(), gpu_wide(), SETTLE_FRAMES);
}

void gpu_upscale_cycle(void) {
    int m = (gpu_upscale_setting() + 1) % 4;
    __atomic_store_n(&upscale_mode, m, __ATOMIC_RELEASE);
    static const char *const names[4] = {"off", "quality (1.5x)", "balanced (1.7x)", "performance (2x)"};
    fprintf(stderr, "yw4: gpu: upscaling %s: the 3D at %d lines\n", names[m], gpu_render_height());
}

int gpu_render_height(void) {
    int h = gpu_res_height(), m = gpu_upscale();
    return m ? (int)((float)h / upscale_ratio[m] + 0.5f) : h;
}

/* The picture settings in one line for the log and the perf summary (issue #12, 2026-11-16: a player measured FSR
 * slower than no anti-aliasing, and neither the screenshots nor the log said whether upscaling was on). FSR or
 * DLSS with upscaling off is anti-aliasing at full size: it costs GPU time and saves none, said in so many words. */
void gpu_picture_text(char *buf, size_t n) {
    static const char *const aa[7] = {"off", "FXAA", "SMAA", "TAA", "FSR", "DLSS", "XeSS"};
    static const char *const up[4] = {"off", "quality (1.5x)", "balanced (1.7x)", "performance (2x)"};
    static const char *const fg[3] = {"off", "FSR", "DLSS"};
    int a = gpu_aa(), u = gpu_upscale(), s = gpu_sharpen(), f = gpu_fg();
    const char *note = a >= 4 && !u ? " (anti-aliasing only at full size: no speed-up)"
                       : !u && gpu_upscale_setting() ? " (the choice needs FSR, DLSS or XeSS anti-aliasing)" : "";
    /* the shadows too (issues #8 and #14: the heaviest settings, and the shadow mask flickered on one AMD card);
     * soft shadows as the panel names them (OFF, X1, X2, X4); contact shadows need our shadow mask (the panel
     * greys the row out with the game's) */
    static const char *const soft[4] = {"off", "x1", "x2", "x4"};
    int mask = shadow_mask_native(), contact = gpu_contact() != 0;
    snprintf(buf, n,
             "anti-aliasing %s, upscaling %s%s, the 3D at %d of %d lines, sharpening %d%%, frame generation %s; "
             "shadows %d, soft %s, contact %s, shadow pass %s, shadow mask %s",
             aa[a], up[u], note, gpu_render_height(), gpu_res_height(), s, fg[f], gpu_shadow_res(),
             soft[gpu_pcss_level() & 3], !contact ? "off" : mask ? "on" : "on (unused: needs our shadow mask)",
             shadow_pass_ours() ? "ours" : "the game's", mask ? "ours" : "the game's");
}

/* Logged at the first present and whenever it changes (gpu_sizes_settle); how often it changed after the first,
 * for the perf summary (its averages then mix settings). */
static int picture_changes;
int gpu_picture_changes(void) { return __atomic_load_n(&picture_changes, __ATOMIC_RELAXED); }

static void picture_log(void) {
    static char last[400];
    char now[400];
    gpu_picture_text(now, sizeof now);
    if (!strcmp(now, last)) return;
    if (last[0]) __atomic_add_fetch(&picture_changes, 1, __ATOMIC_RELAXED);
    memcpy(last, now, sizeof last);
    fprintf(stderr, "yw4: picture: %s\n", now);
}

static void more_remove(uint64_t addr) {
    if (!addr) return;
    for (int i = 0; i < UPSCALED_MORE; i++) {
        uint64_t a = addr;
        __atomic_compare_exchange_n(&upscaled_more[i], &a, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
}

/* color != 0: the anti-aliasing point (gpu_aa.c); 0: the present, or the upscale failed. */
void gpu_upscale_begin(uint64_t color, uint64_t depth) {
    __atomic_store_n(&upscaled_depth, depth, __ATOMIC_RELEASE);
    __atomic_store_n(&upscaled_scene, color, __ATOMIC_RELEASE);
    if (!gpu_upscale()) {
        for (int i = 0; i < UPSCALED_MORE; i++) __atomic_store_n(&upscaled_more[i], 0, __ATOMIC_RELEASE);
        return;
    }
    more_remove(color), more_remove(depth);  /* the scene's images are named by upscaled_scene/depth instead */
}

/* A colour target drawn into before the anti-aliasing point: a 3D target, at the render size. */
void gpu_upscale_drop(const NvnTexture *t) {
    if (t && t->addr) more_remove(t->addr);
}

int gpu_upscaled(const NvnTexture *t) {
    uint64_t a = __atomic_load_n(&upscaled_scene, __ATOMIC_ACQUIRE), d = __atomic_load_n(&upscaled_depth, __ATOMIC_ACQUIRE);
    if (!t || !t->addr) return 0;
    if (a && (t->addr == a || t->addr == d)) return 1;
    for (int i = 0; i < UPSCALED_MORE; i++)
        if (__atomic_load_n(&upscaled_more[i], __ATOMIC_ACQUIRE) == t->addr) return 1;
    return 0;
}

static int screen_sized(const NvnTexture *t);

/* A colour target of a draw that follows the anti-aliasing point (the caller checks). While the scene image is
 * the output-sized one, a full-size screen image drawn into is output-sized too (and stays so, see upscaled_more): without
 * this the game's copy of the upscaled scene into its second image shrank it back to the render size, and the
 * copy into the window's image stretched that (DLSS and FSR quality looked like a plain 1.5x stretch,
 * 2026-11-10). Smaller images (the game's half-size copies) keep the render size's ratio. */
void gpu_upscale_also(const NvnTexture *t) {
    if (!t || !t->addr || !__atomic_load_n(&upscaled_scene, __ATOMIC_ACQUIRE) || gpu_upscaled(t)) return;
    if (!screen_sized(t) || gpu_is_presented(t->addr)) return;
    if (!((t->layout.width == 1600 && t->layout.height == 900) || (t->layout.width == 1920 && t->layout.height == 1080)))
        return;
    for (int i = 0; i < UPSCALED_MORE; i++) {
        uint64_t empty = 0;
        if (__atomic_compare_exchange_n(&upscaled_more[i], &empty, t->addr, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return;
    }
    /* all used: the oldest goes (its image is made again at the render size on its next use) */
    unsigned i = __atomic_fetch_add(&upscaled_more_next, 1, __ATOMIC_ACQ_REL) % UPSCALED_MORE;
    __atomic_store_n(&upscaled_more[i], t->addr, __ATOMIC_RELEASE);
}

/* The screen-sized targets: GPU-only 2D images of one of these sizes. The window image (1920x1080)
 * too: the game copies the 3D view into its top-left 1600x900 and presents that crop (gpu_present
 * scales the crop with it). The engine can also render the scene at 1920x1080 (it makes its targets
 * that size first at start, then 1600x900 at the same addresses), with smaller copies of that:
 * 960x540, 639x359, 480x270 seen so far; all get the same factor so their ratios hold. */
/* The battle's start grows the 3D view in steps of 32 x 18 from 1600x900 towards 1920x1080 (1632x918 ...
 * 1888x1062, seen 2026-10-28), with its smaller copies at 1/2, 1/3, 1/4 and 1/8 (rounded down): the
 * divisor of w x h in that chain, 0 if it is not one. Without it those targets kept the game's shape: a
 * 16:9 battle with the swirl before it left at the sides for a few seconds (widescreen). They are widened
 * but not made larger (image_scale). */
static int zoom_chain(uint32_t w, uint32_t h) {
    static const uint32_t divs[] = {1, 2, 3, 4, 8};
    for (uint32_t k = 1; k < 10; k++)
        for (size_t i = 0; i < sizeof divs / sizeof *divs; i++)
            if (w == (1600 + 32 * k) / divs[i] && h == (900 + 18 * k) / divs[i]) return (int)divs[i];
    return 0;
}

/* Is a game-sized w x h one of the battle zoom's in-between sizes (gpu_aa.c: no DLSS/FSR during them)? */
int gpu_zoom_step(uint32_t w, uint32_t h) { return zoom_chain(w, h) != 0; }

static int screen_sized(const NvnTexture *t) {
    static const uint16_t sizes[][2] = {{1600, 900}, {800, 450}, {533, 300}, {400, 225}, {200, 112}, {120, 67},
                                        {1920, 1080}, {960, 540}, {639, 359}, {480, 270}};
    if (t->target != TARGET_2D || t->layout.levels > 1 || t->layout.layers > 1 || !(t->pool_flags & POOL_CPU_NO_ACCESS))
        return 0;
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++)
        if (t->layout.width == sizes[i][0] && t->layout.height == sizes[i][1]) return 1;
    return zoom_chain(t->layout.width, t->layout.height) != 0;
}

/* How much larger t's image is made (0 / 0: not). */
/* Effects resolution: the game draws its shadow mask, lamp lights, lighting inputs and effects into
 * half-size targets (800x450, 960x540 in the 1920x1080 chain) and spreads them over the picture, which
 * softens shadow edges and makes them blocky up close. FULL makes those targets twice as large as the
 * rest (the 3D view's size); their readers sample them in 0..1 coordinates. YW4_EFFECTS=0 (the game's,
 * half) / 1 (full) at start. */
static int effects_full = -1;

int gpu_effects_full(void) {
    int f = __atomic_load_n(&effects_full, __ATOMIC_ACQUIRE);
    if (f < 0) {
        const char *e = getenv("YW4_EFFECTS");
        f = e && atoi(e) == 1;
        __atomic_store_n(&effects_full, f, __ATOMIC_RELEASE);
    }
    return f;
}

void gpu_effects_cycle(void) {
    int f = !gpu_effects_full();
    __atomic_store_n(&effects_full, f, __ATOMIC_RELEASE);
    fprintf(stderr, "yw4: gpu: effects at %s resolution\n", f ? "full" : "half (the game's)");
}

/* The distance blur's half-size images stay half size even then: its blur comes mostly from that low
 * resolution, so full-size images would weaken it (+60% distant detail in the bamboo forest) and blur its
 * own setting (gpu_dof). gpu_draw.c names them from the draws that use them; the image is made again at the
 * right size from the next use on. */
enum { KEEP_RATIO = 16 };
static uint64_t keep_ratio[KEEP_RATIO];

void gpu_keep_game_ratio(const NvnTexture *t) {
    if (!t || !t->addr) return;
    for (int i = 0; i < KEEP_RATIO; i++) {
        uint64_t a = __atomic_load_n(&keep_ratio[i], __ATOMIC_ACQUIRE);
        if (a == t->addr) return;
        if (!a && __atomic_compare_exchange_n(&keep_ratio[i], &a, t->addr, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            fprintf(stderr, "yw4: gpu: distance-blur image at %#" PRIx64 " (%ux%u) keeps the game's size ratio\n", t->addr,
                    t->layout.width, t->layout.height);
            return;
        }
    }
}

static int half_sized(const NvnTexture *t) {
    if (!((t->layout.width == 800 && t->layout.height == 450) || (t->layout.width == 960 && t->layout.height == 540)))
        return 0;
    for (int i = 0; i < KEEP_RATIO; i++)
        if (__atomic_load_n(&keep_ratio[i], __ATOMIC_ACQUIRE) == t->addr) return 0;
    /* YW4_EFFECTS_KEEP=<hex addr>[,...]: these keep the game's ratio too (to find which image an effect
     * that breaks at full size reads) */
    static uint64_t keep[16];
    static int nkeep = -1;
    if (nkeep < 0) {
        int n = 0;
        const char *e = getenv("YW4_EFFECTS_KEEP");
        while (e && *e && n < 16) {
            char *end;
            keep[n] = strtoull(e, &end, 16);
            if (end == e) break;
            n++;
            e = *end == ',' ? end + 1 : end;
        }
        __atomic_store_n(&nkeep, n, __ATOMIC_RELEASE);
    }
    for (int i = 0; i < nkeep; i++)
        if (keep[i] == t->addr) return 0;
    return 1;
}

/* The game's height a screen-sized target belongs to: battles draw the 3D at 1920x1080 (with 960x540, 639x359,
 * 480x270 copies) instead of 1600x900, so those are made the chosen height from 1080, not 900; with 900 a 4K
 * battle was drawn at 4608x2592 (44% more pixels than 4K: DLSS alone took 23 ms a frame, 2026-11-01). The
 * window images (1920x1080 too) keep 900: the game copies the 1600x900 view into their top-left corner. */
static uint32_t base_height(const NvnTexture *t) {
    uint32_t w = t->layout.width, hh = t->layout.height;
    int battle = (w == 1920 && hh == 1080) || (w == 960 && hh == 540) || (w == 639 && hh == 359) || (w == 480 && hh == 270);
    return battle && !gpu_is_presented(t->addr) ? 1080u : 900u;
}

/* screen: screen_sized(t), worked out once by key_of. */
static void image_scale(const NvnTexture *t, int screen, uint32_t *num, uint32_t *den) {
    *num = *den = 0;
    /* Only a screen-sized target or the shadow map's shape can be scaled: a plain texture (most of them) leaves
     * here before the settings below are asked (they were ~4% of the GPU worker's time, 2026-11-17). Same result. */
    int shadow_shape = t->layout.width == 1024 && t->layout.height == 1024 && t->layout.layers == 3 &&
                       t->layout.levels <= 1 && t->pool_flags & POOL_CPU_NO_ACCESS;
    if (!screen && !shadow_shape) return;
    int res = gpu_shadow_res(), h = gpu_render_height();
    if (gpu_upscale() && (gpu_is_presented(t->addr) || gpu_upscaled(t))) h = gpu_res_height();  /* output-sized */
    if (res != 1024 && t->layout.width == 1024 && t->layout.height == 1024 && t->layout.layers == 3 &&
        t->layout.levels <= 1 && t->pool_flags & POOL_CPU_NO_ACCESS &&
        aspect_of(gpu_format(t->format)) & VK_IMAGE_ASPECT_DEPTH_BIT)
        *num = (uint32_t)res, *den = 1024;
    /* the battle's zoom chain is widened (key_of) but keeps the game's resolution: each step is a new size,
     * so a new set of images, and nine sets at 4K ran the GPU out of memory (2026-10-28) */
    else if (zoom_chain(t->layout.width, t->layout.height))
        return;
    else if (screen && gpu_effects_full() && half_sized(t))
        *num = 2 * (uint32_t)h, *den = base_height(t);
    else if (screen && (uint32_t)h != base_height(t))
        *num = (uint32_t)h, *den = base_height(t);
}

static ImageKey key_of(const NvnTexture *t) {
    ImageKey k;
    memset(&k, 0, sizeof k);
    k.addr = t->addr, k.format = t->format, k.target = t->target;
    k.width = t->layout.width, k.height = t->layout.height, k.depth = t->layout.depth;
    k.layers = t->layout.layers, k.levels = t->layout.levels;
    k.block_height_log2 = t->layout.block_height_log2, k.block_depth_log2 = t->layout.block_depth_log2;
    k.linear = (t->flags & FLAG_LINEAR) != 0;
    int screen = screen_sized(t);
    image_scale(t, screen, &k.scale_num, &k.scale_den);
    if (screen && gpu_wide()) gpu_wide_factor(&k.wide_num, &k.wide_den);
    return k;
}

/* ImageKey is 64 bytes of whole 8-byte words (no padding): hashed and compared a word at a time, in line. The byte
 * hash and the library memcmp were ~3% of the GPU worker (every texture lookup, 2026-11-17). */
_Static_assert(sizeof(ImageKey) == 64, "ImageKey: 8 whole words");
static int key_same(const ImageKey *a, const ImageKey *b) {
    uint64_t x[8], y[8], d = 0;
    memcpy(x, a, 64), memcpy(y, b, 64);
    for (int i = 0; i < 8; i++) d |= x[i] ^ y[i];
    return d == 0;
}

static uint32_t key_hash(const ImageKey *k) {
    uint64_t w[8], h = 0xCBF29CE484222325ull;
    memcpy(w, k, 64);
    for (int i = 0; i < 8; i++) h = (h ^ w[i]) * 0x100000001B3ull, h ^= h >> 29;
    return (uint32_t)(h ^ h >> 32) % IMAGE_BUCKETS;
}

/* Bumped when an image is freed: a texture's remembered image (found) is only used while its
 * epoch is current, and its description must still match. Draws look their textures up several
 * times each; the hash and the bucket's list cost more than the compare. */
static uint32_t image_epoch = 1;

GpuImage *image_find(const NvnTexture *t) {
    ImageKey k = key_of(t);
    GpuImage *m = t->found;
    if (m && t->found_epoch == image_epoch && key_same(&m->key, &k)) return m;
    for (GpuImage *g = images[key_hash(&k)]; g; g = g->next)
        if (key_same(&g->key, &k)) {
            ((NvnTexture *)t)->found = g, ((NvnTexture *)t)->found_epoch = image_epoch;
            return g;
        }
    return NULL;
}

int gpu_needs_transfer(const NvnTexture *t) {
    GpuImage *g = image_find(t);
    return !g || t->cpu_written || reupload_due(t, g);
}

static void image_destroy(GpuImage *g);  /* below, after GpuView */

/* ---- image memory: images up to IMAGE_SLICE_MAX take slices of shared IMAGE_BLOCK blocks; an allocation of
 * their own each (0.11 ms) was ~40 ms of an area's 380 new textures (2026-11-02). Bigger ones (screen targets)
 * keep their own. YW4_IMAGE_BLOCKS=0: every image its own. Only optimal-tiling images share a block, so the
 * buffer-image granularity doesn't matter. gpu_lock held. */
enum { IMAGE_BLOCK = 64u << 20, IMAGE_SLICE_MAX = 16u << 20 };
typedef struct {
    VkDeviceSize off, size;
} FreeRange;
typedef struct MemBlock {
    struct MemBlock *next;
    VkDeviceMemory mem;
    uint32_t type;
    VkDeviceSize used;
    FreeRange *free;  /* by offset, neighbours merged */
    int nfree, cap;
} MemBlock;
static MemBlock *blocks;

static void range_insert(MemBlock *b, int i, VkDeviceSize off, VkDeviceSize size) {
    if (b->nfree == b->cap) {
        int cap = b->cap ? 2 * b->cap : 16;
        FreeRange *grown = realloc(b->free, (size_t)cap * sizeof *grown);
        if (!grown) gpu_stop("no memory for an image block's free list");
        b->free = grown, b->cap = cap;
    }
    memmove(&b->free[i + 1], &b->free[i], (size_t)(b->nfree - i) * sizeof *b->free);
    b->free[i] = (FreeRange){off, size};
    b->nfree++;
}

static void range_remove(MemBlock *b, int i) {
    memmove(&b->free[i], &b->free[i + 1], (size_t)(b->nfree - i - 1) * sizeof *b->free);
    b->nfree--;
}

/* First fit: the offset of `size` bytes aligned to `align` in b, or UINT64_MAX. */
static VkDeviceSize block_take(MemBlock *b, VkDeviceSize size, VkDeviceSize align) {
    for (int i = 0; i < b->nfree; i++) {
        FreeRange r = b->free[i];
        VkDeviceSize at = (r.off + align - 1) / align * align, end = r.off + r.size;
        if (at + size > end) continue;
        if (at > r.off) {  /* the bit before stays free */
            b->free[i].size = at - r.off;
            if (at + size < end) range_insert(b, i + 1, at + size, end - (at + size));
        } else if (at + size < end) {
            b->free[i] = (FreeRange){at + size, end - (at + size)};
        } else {
            range_remove(b, i);
        }
        b->used += size;
        return at;
    }
    return UINT64_MAX;
}

static void block_give(MemBlock *b, VkDeviceSize off, VkDeviceSize size) {
    int i = 0;
    while (i < b->nfree && b->free[i].off < off) i++;
    range_insert(b, i, off, size);
    if (i + 1 < b->nfree && b->free[i].off + b->free[i].size == b->free[i + 1].off)  /* with the one after */
        b->free[i].size += b->free[i + 1].size, range_remove(b, i + 1);
    if (i > 0 && b->free[i - 1].off + b->free[i - 1].size == b->free[i].off)  /* with the one before */
        b->free[i - 1].size += b->free[i].size, range_remove(b, i);
    b->used -= size;
}

/* Memory for g's image, bound: a slice of a block, else its own. */
static void image_memory(GpuImage *g) {
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(vk.device, g->image, &mr);
    uint32_t type = vk_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    static int on = -1;
    if (on < 0) on = !getenv("YW4_IMAGE_BLOCKS") || atoi(getenv("YW4_IMAGE_BLOCKS"));
    if (on && mr.size <= IMAGE_SLICE_MAX) {
        MemBlock *b;
        VkDeviceSize at = UINT64_MAX;
        for (b = blocks; b; b = b->next)
            if (b->type == type && (at = block_take(b, mr.size, mr.alignment)) != UINT64_MAX) break;
        if (!b && (b = calloc(1, sizeof *b))) {
            VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = IMAGE_BLOCK,
                                        .memoryTypeIndex = type};
            if (vkAllocateMemory(vk.device, &mai, NULL, &b->mem) == VK_SUCCESS) {
                b->type = type;
                range_insert(b, 0, 0, IMAGE_BLOCK);
                b->next = blocks, blocks = b;
                at = block_take(b, mr.size, mr.alignment);
            } else {
                free(b), b = NULL;  /* no room for a block: an allocation of its own */
            }
        }
        if (b && at != UINT64_MAX) {
            g->block = b, g->mem_off = at, g->mem_size = mr.size;
            CHECK(vkBindImageMemory(vk.device, g->image, b->mem, at));
            return;
        }
    }
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = type};
    CHECK(vkAllocateMemory(vk.device, &mai, NULL, &g->mem));
    CHECK(vkBindImageMemory(vk.device, g->image, g->mem, 0));
}

/* image_destroy: g's memory back (after its image is destroyed). A block that empties goes too, unless it is
 * its memory type's last. */
static void image_memory_free(GpuImage *g) {
    if (!g->block) {
        vkFreeMemory(vk.device, g->mem, NULL);
        return;
    }
    MemBlock *b = g->block;
    block_give(b, g->mem_off, g->mem_size);
    if (b->used) return;
    int others = 0;
    for (MemBlock *o = blocks; o; o = o->next) others |= o != b && o->type == b->type;
    if (!others) return;
    for (MemBlock **pp = &blocks; *pp; pp = &(*pp)->next)
        if (*pp == b) {
            *pp = b->next;
            break;
        }
    vkFreeMemory(vk.device, b->mem, NULL);
    free(b->free);
    free(b);
}

/* Images taken out of the table, the GPU done with them, waiting to be destroyed a few a frame:
 * destroying a few hundred at once (an area's textures after leaving it) stalled one frame for
 * 55-92 ms (2026-11-02, the owner's session). */
static GpuImage *dying;
enum { DESTROY_PER_FRAME = 8 };

/* Takes out of the table the images no texture has used for `unused_frames` (resolution changes
 * leave old render targets behind) once the GPU is done with them, to be destroyed over the next
 * frames (destroy_some); `scaled_only`: only the screen-sized ones made at the 3D's scale or the
 * aspect ratio's width. gpu_lock held. */
static void evict_images(uint64_t unused_frames, int scaled_only) {
    uint64_t done = completed();
    int freed = 0;
    for (int b = 0; b < IMAGE_BUCKETS; b++)
        for (GpuImage **pp = &images[b]; *pp;) {
            GpuImage *g = *pp;
            if (g->last_frame + unused_frames < present_count && g->last_seq <= done &&
                (!scaled_only || g->key.scale_den || g->key.wide_den)) {
                *pp = g->next;
                g->next = dying;
                dying = g;
                freed++;
            } else {
                pp = &g->next;
            }
        }
    if (freed) image_epoch++;  /* textures' remembered images (NvnTexture.found) are looked up again */
    if (freed && nvn_stats_enabled()) fprintf(stderr, "yw4: gpu: %d unused images to free\n", freed);
}

/* A size setting just changed: takes out every image made at the old picture size (the 3D's scale or the aspect
 * ratio's width) at once, before the new size's are made, so the two sets never take video memory together.
 * Not: the shadow maps (square, their own size setting) and the images the window may still be showing (the
 * presented ones; they go with the 8-frame eviction). The caller has waited for the GPU. gpu_lock held. */
static int evict_resized_images(void) {
    uint64_t done = completed();  /* not one the command buffer being recorded uses */
    int freed = 0;
    for (int b = 0; b < IMAGE_BUCKETS; b++)
        for (GpuImage **pp = &images[b]; *pp;) {
            GpuImage *g = *pp;
            int resized = g->key.wide_den || (g->key.scale_den && g->key.width != g->key.height);
            if (resized && g->last_seq <= done && !gpu_is_presented(g->key.addr)) {
                *pp = g->next;
                g->next = dying;
                dying = g;
                freed++;
            } else {
                pp = &g->next;
            }
        }
    if (freed) image_epoch++;
    return freed;
}

/* A new GPU-only 2D target at `addr` supersedes the images of other sizes there that no texture used this frame and
 * the GPU is done with: they go to be destroyed now, not after 300 unused frames. The Demon Hand's zoom makes its
 * five blur targets a little larger every frame at the same addresses: hundreds of old ones piled up (1.1 GiB, new
 * 64 MiB blocks), frames of 150-330 ms (2026-11-11). Not at an address the window may still be showing (as
 * evict_resized_images). A screen target whose other layout fits is never here: image_relayout gave it the new key
 * and no image was made. gpu_lock held. */
static void retire_superseded(uint64_t addr, const GpuImage *keep) {
    if (gpu_is_presented(addr)) return;
    uint64_t done = completed();
    int freed = 0;
    for (int b = 0; b < IMAGE_BUCKETS; b++)
        for (GpuImage **pp = &images[b]; *pp;) {
            GpuImage *g = *pp;
            if (g != keep && g->key.addr == addr && g->last_frame < present_count && g->last_seq <= done) {
                *pp = g->next;
                g->next = dying;
                dying = g;
                freed++;
            } else {
                pp = &g->next;
            }
        }
    if (freed) image_epoch++;  /* textures' remembered images are looked up again */
}

/* A size setting changed (resolution, upscaling, aspect ratio): the old size's screen-sized targets go 8 frames
 * later (unused for 4), not after 300 unused frames: cycling through the aspect ratios kept every size's set
 * (7680x2160 at 32:9) and overflowed video memory, ~400 ms frames until they went (2026-10-29). And the old size's
 * 3D targets go at once, once the GPU is done (with frame generation, the whole device), before the first image of
 * the new size is made: with DLSS at 4K, 21:9 -> 32:9 still had both sets in video memory (5.8 GB against
 * 4.5 settled) and ~25 frames of 200+ ms GPU time, ~6 s (2026-11-10). Called before an image is made and at each
 * present. gpu_lock held. */
static uint64_t quick_evict_at;
static void destroy_some(int n);
static void size_change_check(void) {
    static int last_sizes = -1;
    int sizes = gpu_res_height() << 8 | gpu_upscale() << 4 | gpu_wide();
    if (sizes == last_sizes) return;
    static int at_once = -1;  /* YW4_SIZE_FREE=0: only the 8-frame eviction (A/B tests) */
    if (at_once < 0) at_once = !(getenv("YW4_SIZE_FREE") && *getenv("YW4_SIZE_FREE") == '0');
    if (last_sizes >= 0) quick_evict_at = present_count + 8;
    if (last_sizes >= 0 && at_once) {
        gpu_wait(gpu_submitted(), UINT64_MAX);
        if (gpu_fg()) {
            /* frame generation: the last frame's depth and motion were tagged for Streamline until its present
             * (synchronous, gpu_present -> window_present_image, done by now) and FSR's work is on the queue too:
             * all of it finishes first, as when frame generation switches (window.c) */
            vk_wait_idle();
        }
        int n = evict_resized_images();
        destroy_some(INT_MAX);
        fprintf(stderr, "yw4: gpu: size setting changed: %d images of the old size freed at once\n", n);
    }
    last_sizes = sizes;
}

/* gpu_present: destroys a few of the images evict_images took out. gpu_lock held. */
static void destroy_some(int n) {
    while (dying && n-- > 0) {
        GpuImage *g = dying;
        dying = g->next;
        image_destroy(g);
    }
}

/* A screen-sized target with no image under its key: the image the same address has under another layout, when
 * the Vulkan image would be the same (format, real size), under the new key instead of a new one. The engine
 * keeps two layouts of its screen targets at the same addresses, 1600x900 and its fractions in the field and
 * 1920x1080 and its fractions in battles, and we make both the chosen size: every battle start and every return
 * to the field made the ~24 images again (at 5120x2160: 240 ms in one frame, then ~2 s of slow frames, owner
 * 2026-11-10) while the other layout's set stayed in video memory until unused for 300 frames. On the console
 * the two layouts share the memory, so the contents staying is as there. gpu_lock held. */
static GpuImage *image_relayout(const NvnTexture *t) {
    ImageKey k = key_of(t);
    if (!(k.scale_den || k.wide_den) || !screen_sized(t)) return NULL;
    uint32_t sn = k.scale_den ? k.scale_num : 1, sd = k.scale_den ? k.scale_den : 1;
    uint32_t wn = k.wide_den ? k.wide_num : 1, wd = k.wide_den ? k.wide_den : 1;
    uint32_t w = gpu_scaled(gpu_scaled(t->layout.width, sn, sd), wn, wd), h = gpu_scaled(t->layout.height, sn, sd);
    VkFormat fmt = gpu_format(t->format);
    for (int b = 0; b < IMAGE_BUCKETS; b++)
        for (GpuImage **pp = &images[b]; *pp; pp = &(*pp)->next) {
            GpuImage *g = *pp;
            if (g->key.addr != k.addr || g->format != fmt || g->width != w || g->height != h) continue;
            if (g->key.target != k.target || g->key.depth != k.depth || g->key.layers != k.layers ||
                g->key.levels != k.levels || !(g->key.scale_den || g->key.wide_den))
                continue;
            static int logged;
            if (logged++ < 48)
                fprintf(stderr, "yw4: gpu: target at %#" PRIx64 " (%ux%u) kept for the game's %ux%u layout (was %ux%u)\n",
                        k.addr, w, h, k.width, k.height, g->key.width, g->key.height);
            *pp = g->next;
            g->key = k;
            g->scale_num = sn, g->scale_den = sd, g->wide_num = wn, g->wide_den = wd;
            uint32_t bucket = key_hash(&k);
            g->next = images[bucket];
            images[bucket] = g;
            image_epoch++;
            return g;
        }
    return NULL;
}

/* No texture finds g any more; it is freed as any unused image (the GPU may still read it). gpu_lock held. */
static void image_forget(GpuImage *g) {
    GpuImage **pp = &images[key_hash(&g->key)];
    while (*pp && *pp != g) pp = &(*pp)->next;
    if (*pp) *pp = g->next;
    g->key.addr = UINT64_MAX;
    uint32_t bucket = key_hash(&g->key);
    g->next = images[bucket], images[bucket] = g;
    image_epoch++;
}

GpuImage *image_of(VkCommandBuffer cb, NvnTexture *t) {
    GpuImage *g = image_find(t);
    if (!g && t->pool_flags & POOL_CPU_NO_ACCESS && (g = image_relayout(t)) != NULL)
        ((NvnTexture *)t)->found = g, ((NvnTexture *)t)->found_epoch = image_epoch;
    int due = g && (reupload_due(t, g) || t->cpu_written);
    if (due && gpu_hd_picture(t) != g->hd) {  /* another picture in that memory now: an image of the other size */
        image_forget(g);
        g = NULL;
    }
    if (g) {
        g->last_frame = present_count, g->last_seq = cur ? cur->seq : g->last_seq;
        if (due) {
            upload(cb, t, g);
            t->cpu_written = 0;
        }
        return g;
    }
    size_change_check();  /* the old size's images go before the new size's are made */
    int64_t made_at = host_now_ns();  /* a new image: timed for the stall report (its upload included) */
    VkFormat fmt = gpu_format(t->format);
    if (fmt == VK_FORMAT_UNDEFINED || t->target == TARGET_BUFFER || t->samples > 1)
        gpu_stop("texture format %#x target %u samples %u", t->format, t->target, t->samples);
    if (t->levels > 16) gpu_stop("texture with %u levels", t->levels);
    g = calloc(1, sizeof *g);
    if (!g) gpu_stop("out of host memory for an image");
    if ((g->hd = gpu_hd_picture(t)) != NULL) fmt = gpu_hd_format(fmt);
    g->key = key_of(t);
    g->last_frame = present_count, g->last_seq = cur ? cur->seq : 0;
    uint32_t bucket = key_hash(&g->key);
    g->next = images[bucket];
    images[bucket] = g;
    g->format = fmt;
    g->aspect = aspect_of(fmt);
    g->width = t->layout.width, g->height = t->layout.height, g->depth = t->layout.depth ? t->layout.depth : 1;
    g->layers = t->layout.layers ? t->layout.layers : 1, g->levels = t->layout.levels ? t->layout.levels : 1;
    g->scale_num = g->key.scale_den ? g->key.scale_num : 1, g->scale_den = g->key.scale_den ? g->key.scale_den : 1;
    g->wide_num = g->key.wide_den ? g->key.wide_num : 1, g->wide_den = g->key.wide_den ? g->key.wide_den : 1;
    if (g->hd) g->width = g->hd->width, g->height = g->hd->height, g->levels = g->hd->levels;
    if (g->key.scale_den || g->key.wide_den) {
        g->width = gpu_scaled(gpu_scaled(g->width, g->scale_num, g->scale_den), g->wide_num, g->wide_den);
        g->height = gpu_scaled(g->height, g->scale_num, g->scale_den);
        static int logged;
        int half = (t->layout.width == 800 || t->layout.width == 960) && g->width >= 2 * t->layout.width - 2;
        if (logged++ < 16 || half)  /* the effects-resolution ones always: they are few */
            fprintf(stderr, "yw4: gpu: target at %#" PRIx64 " format %#x made %ux%u (the game's is %ux%u)\n", t->addr,
                    t->format, g->width, g->height, t->layout.width, t->layout.height);
    } else if (gpu_res_height() != 900 && t->pool_flags & POOL_CPU_NO_ACCESS && t->target == TARGET_2D) {
        /* GPU-only 2D images of other sizes stay the game's: named once per size, to find screen-sized
         * targets of scenes not measured yet (docs/frame.md) */
        static uint32_t seen[64];
        uint32_t wh = t->layout.width << 16 | t->layout.height, i;
        for (i = 0; i < 64 && seen[i] && seen[i] != wh; i++) {}
        if (i < 64 && !seen[i]) {
            seen[i] = wh;
            fprintf(stderr, "yw4: gpu: GPU-only target %ux%u format %#x kept at the game's size\n", t->layout.width,
                    t->layout.height, t->format);
        }
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vk.gpu, fmt, &fp);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    int cube = (t->target == TARGET_CUBE || t->target == TARGET_CUBE_ARRAY) && g->layers % 6 == 0;
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | (cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) |
                 (t->target == TARGET_3D ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : 0),
        .imageType = t->target == TARGET_3D ? VK_IMAGE_TYPE_3D
                     : t->target == TARGET_1D || t->target == TARGET_1D_ARRAY ? VK_IMAGE_TYPE_1D
                                                                                : VK_IMAGE_TYPE_2D,
        .format = fmt, .extent = {g->width, g->height, g->depth}, .mipLevels = g->levels, .arrayLayers = g->layers,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    host_crumb("create image", ((uint64_t)ici.extent.width << 32) | ici.extent.height, ici.format);
    CHECK(vkCreateImage(vk.device, &ici, NULL, &g->image));
    if (t->addr && t->pool_flags & POOL_CPU_NO_ACCESS && t->target == TARGET_2D) retire_superseded(t->addr, g);
    image_memory(g);
    VkImageSubresourceRange all = {g->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = g->image, .subresourceRange = all};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1,
                         &b);
    if (nvn_stats_enabled())
        fprintf(stderr, "yw4: gpu: image %ux%u format %#x flags %#x stride %" PRIu64 " block height log2 %u pool flags %#x at %#" PRIx64
                        " (frame %" PRIu64 ")%s\n",
                g->width, g->height, t->format, t->flags, t->stride, t->layout.block_height_log2, t->pool_flags, t->addr,
                present_count,
                t->cpu_written ? ", WriteTexels before first use" : "");
    t->cpu_written = 0;
    if (t->addr && !(t->pool_flags & POOL_CPU_NO_ACCESS)) {
        upload(cb, t, g);
    } else {  /* rendered by the GPU: starts as zeros */
        if (g->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
            VkClearColorValue zero = {{0}};
            vkCmdClearColorImage(cb, g->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        } else {
            VkClearDepthStencilValue zero = {0};
            vkCmdClearDepthStencilImage(cb, g->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        }
        full_barrier(cb);
    }
    gpu_stall_add(STALL_IMAGE, host_now_ns() - made_at);
    return g;
}

struct GpuView {
    GpuView *next;
    VkImageViewType type;
    VkFormat format;
    uint32_t level0, nlevels, layer0, nlayers;
    VkComponentMapping sw;
    VkImageAspectFlags aspect;
    VkImageView view;
};

static void image_destroy(GpuImage *g) {
    image_epoch++;
    static int vlog = -1;  /* with validation: the views freed, to match "destroyed while in use" errors */
    if (vlog < 0) vlog = getenv("YW4_VULKAN_VALIDATION") != NULL;
    for (GpuView *v = g->views, *n; v; v = n) {
        n = v->next;
        if (vlog)
            fprintf(stderr, "yw4: gpu: freeing image %#" PRIx64 " (%ux%u, format %d), view %#" PRIx64 "\n", g->key.addr,
                    g->width, g->height, (int)g->format, (uint64_t)v->view);
        vkDestroyImageView(vk.device, v->view, NULL);
        free(v);
    }
    vkDestroyImage(vk.device, g->image, NULL);
    image_memory_free(g);
    free(g);
}

static VkImageView view_of(GpuImage *g, VkImageViewType type, VkFormat fmt, uint32_t level0, uint32_t nlevels,
                           uint32_t layer0, uint32_t nlayers, VkComponentMapping sw, VkImageAspectFlags aspect) {
    for (GpuView *v = g->views; v; v = v->next)
        if (v->type == type && v->format == fmt && v->level0 == level0 && v->nlevels == nlevels && v->layer0 == layer0 &&
            v->nlayers == nlayers && !memcmp(&v->sw, &sw, sizeof sw) && v->aspect == aspect)
            return v->view;
    GpuView *v = calloc(1, sizeof *v);
    if (!v) gpu_stop("out of host memory for an image view");
    *v = (GpuView){g->views, type, fmt, level0, nlevels, layer0, nlayers, sw, aspect, VK_NULL_HANDLE};
    VkImageViewCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g->image, .viewType = type,
                                .format = fmt, .components = sw,
                                .subresourceRange = {aspect, level0, nlevels, layer0, nlayers}};
    CHECK(vkCreateImageView(vk.device, &ci, NULL, &v->view));
    g->views = v;
    return v->view;
}

VkImageView gpu_render_view(VkCommandBuffer cb, NvnTexture *t, const NvnTextureView *v, int has_view, uint32_t *w,
                            uint32_t *h) {
    GpuImage *g = image_of(cb, t);
    uint32_t level = has_view && v->setmask & 1 ? v->base_level : 0;
    uint32_t layer0 = has_view && v->setmask & 2 ? v->min_layer : 0;
    uint32_t nlayers = has_view && v->setmask & 2 && v->num_layers ? v->num_layers : 1;
    VkFormat fmt = has_view && v->setmask & 4 ? gpu_format(v->format) : g->format;
    if (fmt == VK_FORMAT_UNDEFINED) gpu_stop("render target view format %#x", v->format);
    if (level >= g->levels || layer0 + nlayers > g->layers) gpu_stop("render target view outside its texture");
    *w = g->width >> level ? g->width >> level : 1;
    *h = g->height >> level ? g->height >> level : 1;
    VkComponentMapping id = {0};
    return view_of(g, nlayers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, fmt, level, 1, layer0, nlayers,
                   id, g->aspect);
}

VkImageView gpu_sample_view(VkCommandBuffer cb, NvnTexture *t, const NvnTextureView *v, int has_view,
                            VkImageViewType type) {
    GpuImage *g = image_of(cb, t);
    if ((type == VK_IMAGE_VIEW_TYPE_3D) != (t->target == TARGET_3D)) return gpu_dummy_view(cb, type);
    uint32_t level0 = has_view && v->setmask & 1 ? v->base_level : 0;
    uint32_t nlevels = has_view && v->setmask & 1 && v->num_levels ? v->num_levels : g->levels - level0;
    uint32_t layer0 = has_view && v->setmask & 2 ? v->min_layer : 0;
    uint32_t nlayers = has_view && v->setmask & 2 && v->num_layers ? v->num_layers : g->layers - layer0;
    if (level0 >= g->levels || layer0 >= g->layers) return gpu_dummy_view(cb, type);
    if (g->hd) level0 = 0, nlevels = g->levels;  /* ours has more levels than a view made for the game's */
    if (level0 + nlevels > g->levels) nlevels = g->levels - level0;
    if (layer0 + nlayers > g->layers) nlayers = g->layers - layer0;
    if (type == VK_IMAGE_VIEW_TYPE_2D || type == VK_IMAGE_VIEW_TYPE_3D) nlayers = 1;
    if (type == VK_IMAGE_VIEW_TYPE_CUBE) {
        /* A view of a cube texture counts its layers in cubes: the game's ambient cube map has a
         * view of layers 0+1, which is the whole cube (6 faces), not one face. */
        if (t->target == TARGET_CUBE || t->target == TARGET_CUBE_ARRAY) {
            if (nlayers < 6) layer0 *= 6;
        }
        if (layer0 + 6 > g->layers) return gpu_dummy_view(cb, type);
        nlayers = 6;
    }
    VkFormat fmt = has_view && v->setmask & 4 ? gpu_format(v->format) : g->format;
    if (fmt == VK_FORMAT_UNDEFINED) gpu_stop("texture view format %#x", v->format);
    if (g->hd) fmt = gpu_hd_format(fmt);
    VkImageAspectFlags aspect = g->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : g->aspect;
    VkComponentMapping sw = {0};  /* identity */
    if (aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        /* NVN swizzle: 0 zero, 1 one, 2..5 r g b a; all zero means never set (identity) */
        const uint8_t *s = has_view && v->setmask & 8 ? v->swizzle : t->swizzle;
        int set = s[0] | s[1] | s[2] | s[3];
        uint8_t c[4];
        for (int i = 0; i < 4; i++) c[i] = set && s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
        if (gpu_format_alpha_one(has_view && v->setmask & 4 ? v->format : t->format))
            for (int i = 0; i < 4; i++)
                if (c[i] == 5) c[i] = 1;
        sw = (VkComponentMapping){(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1),
                                  (VkComponentSwizzle)(c[2] + 1), (VkComponentSwizzle)(c[3] + 1)};
    }
    return view_of(g, type, fmt, level0, nlevels, layer0, nlayers, sw, aspect);
}

/* A view a compute shader writes into (imageStore): level 0, layer 0, no swizzle (storage views allow none). NULL when
 * the format can't be written that way: such an image was made without storage use (image creation above). The game's
 * one compute shader with an image so far is a plain texture copy (2f3ceeb96f58c522). */
VkImageView gpu_storage_view(VkCommandBuffer cb, NvnTexture *t) {
    GpuImage *g = image_of(cb, t);
    if (g->aspect != VK_IMAGE_ASPECT_COLOR_BIT || t->target == TARGET_3D) return VK_NULL_HANDLE;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vk.gpu, g->format, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return VK_NULL_HANDLE;
    return view_of(g, VK_IMAGE_VIEW_TYPE_2D, g->format, 0, 1, 0, 1, (VkComponentMapping){0}, VK_IMAGE_ASPECT_COLOR_BIT);
}

/* A black 1x1 texture of each view type, for unbound texture slots. */
VkImageView gpu_dummy_view(VkCommandBuffer cb, VkImageViewType type) {
    static NvnTexture dummies[8];
    NvnTexture *t = &dummies[type & 7];
    if (!t->layout.width) {
        int cube = type == VK_IMAGE_VIEW_TYPE_CUBE || type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        t->target = type == VK_IMAGE_VIEW_TYPE_3D ? TARGET_3D : cube ? TARGET_CUBE : TARGET_2D_ARRAY;
        t->format = 0x25;  /* RGBA8 */
        t->pool_flags = POOL_CPU_NO_ACCESS;
        t->layout.width = t->layout.height = t->layout.depth = t->layout.levels = 1;
        t->layout.layers = cube ? 6 : 1;
        t->width = t->height = t->depth = t->levels = 1;
    }
    return gpu_sample_view(cb, t, NULL, 0, type);
}

/* The image stays: copies of the texture (texture pool entries, recorded render targets)
 * may still use it, as the memory stays on the Switch. Unused images are freed later
 * (evict_images). */
void gpu_texture_finalize(NvnTexture *t) {
    if (t) t->gpu = NULL;
}

/* ================================================================== samplers */

/* Texture filtering: every sampler the game makes has anisotropic filtering off and picks one mip
 * level per texel (linear within it, nearest between levels: min filter 3), so distant and slanted
 * surfaces drop to small, blurry levels early, in steps (2026-10-27, YW4_SAMPLER_LOG). With this on,
 * mipmapped samplers that don't compare (not the shadow maps) blend between levels and filter
 * anisotropically with up to this many taps. YW4_ANISO=0 (the game's) / 2 / 4 / 8 / 16 (the default)
 * at start, the settings panel (F1) while playing. */
static int aniso = -1;

int gpu_aniso(void) {
    if (!__atomic_load_n(&vk.up, __ATOMIC_ACQUIRE)) return 0;  /* asked before the device exists: decide later */
    int a = __atomic_load_n(&aniso, __ATOMIC_ACQUIRE);
    if (a < 0) {
        const char *e = getenv("YW4_ANISO");
        int v = e ? atoi(e) : 16;
        a = v == 0 || v == 2 || v == 4 || v == 8 ? v : 16;
        if (!vk.sampler_anisotropy) a = 0;
        __atomic_store_n(&aniso, a, __ATOMIC_RELEASE);
    }
    return a;
}

void gpu_aniso_cycle(void) {
    int a = gpu_aniso();
    a = a == 0 ? 2 : a == 2 ? 4 : a == 4 ? 8 : a == 8 ? 16 : 0;
    if (!vk.sampler_anisotropy) a = 0;
    __atomic_store_n(&aniso, a, __ATOMIC_RELEASE);
    fprintf(stderr, "yw4: gpu: texture filtering %s\n", a ? (a == 2 ? "x2" : a == 4 ? "x4" : a == 8 ? "x8" : "x16")
                                                                 : "the game's");
}

/* Upscaling's texture bias (decision 0039): drawn smaller, the 3D would pick smaller mip levels, where fine
 * patterns (nets, perforated fences) average out to a flat colour that FSR has nothing to rebuild from (seen
 * 2026-10-29: the schoolyard's goal net gone, the high fence's panels empty at performance). So the 3D's
 * mipmapped textures are read as at the output's size, and one level finer as AMD recommends: log2(render /
 * output) - 1 (quality -1.58, balanced -1.77, performance -2). Not for the draws after the anti-aliasing point
 * (the UI, drawn at the output's size). YW4_FSR_MIP_BIAS=<x> replaces the -1. */
/* Which draws get it is said per draw (gpu_sampler_scene, from the draw's own "before the composite"), not by the
 * scene being upscaled at the moment (upscaled_scene): the 3D of the next frame is recorded on another thread while
 * this frame's UI is, so with that test the 3D's samplers had no bias at all (2026-11-10: -1 and -4 gave the same
 * picture; DLSS and FSR quality no sharper than a plain stretch on textured surfaces). */
_Thread_local int gpu_sampler_scene;
static float upscale_lod_bias(void) {
    int m = gpu_upscale();
    if (!m || !gpu_sampler_scene) return 0.0f;
    static float extra = 1.0f;  /* 1.0: not read yet */
    if (extra > 0.5f) extra = getenv("YW4_FSR_MIP_BIAS") ? (float)atof(getenv("YW4_FSR_MIP_BIAS")) : -1.0f;
    /* worked out again only when the mode changes: log2f is a library call, and this runs for every texture of
     * every draw (2026-11-17) */
    static int last_m = -1;
    static float last_bias;
    if (m != last_m) last_bias = log2f(upscale_ratio[m] > 0.0f ? 1.0f / upscale_ratio[m] : 1.0f) + extra, last_m = m;
    return last_bias;
}

VkSampler gpu_sampler(const NvnSamplerDesc *d) {
    enum { MAX_SAMPLERS = 1024 };
    static struct {
        NvnSamplerDesc desc;
        int aniso;   /* gpu_aniso() it was made with */
        float bias;  /* ... and upscale_lod_bias() */
        VkSampler s;
    } cache[MAX_SAMPLERS];
    static int n;
    int af = gpu_aniso();
    float ub = upscale_lod_bias();
    /* found through a hash index (was: every sampler made so far compared with the library memcmp, for every
     * texture of every draw, 2026-11-17). NvnSamplerDesc is 16 whole 4-byte fields: hashed as words. */
    _Static_assert(sizeof(NvnSamplerDesc) == 64, "NvnSamplerDesc: 16 whole words");
    enum { SAMPLER_INDEX = 4096 };  /* a power of two, > 2 x MAX_SAMPLERS: probes stay short */
    static int16_t index[SAMPLER_INDEX];  /* cache position + 1; 0: empty */
    uint32_t w[16], ubits;
    memcpy(w, d, 64), memcpy(&ubits, &ub, 4);
    uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t)(uint32_t)af ^ (uint64_t)ubits << 32;
    for (int i = 0; i < 16; i++) h = (h ^ w[i]) * 0x100000001b3ull, h ^= h >> 29;
    uint32_t at = (uint32_t)(h ^ h >> 32) & (SAMPLER_INDEX - 1);
    for (; index[at]; at = (at + 1) & (SAMPLER_INDEX - 1)) {
        int i = index[at] - 1;
        if (cache[i].aniso == af && cache[i].bias == ub && !memcmp(&cache[i].desc, d, sizeof *d)) return cache[i].s;
    }
    if (n == MAX_SAMPLERS) gpu_stop("more than %d different samplers", MAX_SAMPLERS);
    index[at] = (int16_t)(n + 1);  /* the empty slot the search ended on: the new sampler's (made below) */
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = d->mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    uint32_t mf = d->min_filter;
    si.minFilter = mf == 1 || mf == 3 || mf == 5 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mf == 4 || mf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode modes[3];
    int border = 0;
    for (int i = 0; i < 3; i++) switch (d->wrap[i]) {
        case 0: case 7: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
        case 1: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
        case 2: case 3: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; break;
        case 4: case 5: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, border = 1; break;
        case 6: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; break;
        default: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    si.addressModeU = modes[0], si.addressModeV = modes[1], si.addressModeW = modes[2];
    si.minLod = d->lod_min;
    si.maxLod = d->lod_max > 1000 ? VK_LOD_CLAMP_NONE : d->lod_max;
    if (mf <= 1) si.maxLod = si.minLod + 0.25f;  /* no mipmapping: the base level */
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    si.mipLodBias = d->lod_bias;
    if (d->max_aniso > 1) si.anisotropyEnable = VK_TRUE, si.maxAnisotropy = fminf(d->max_aniso, 16);
    if (af && mf >= 2 && !d->compare_mode && si.maxLod > si.minLod + 0.25f) {  /* better filtering (above) */
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        if (si.minFilter == VK_FILTER_LINEAR && (float)af > d->max_aniso)
            si.anisotropyEnable = VK_TRUE, si.maxAnisotropy = fminf((float)af, vk.props.limits.maxSamplerAnisotropy);
    }
    if (ub != 0.0f && mf >= 2 && !d->compare_mode && si.maxLod > si.minLod + 0.25f) si.mipLodBias += ub;  /* above */
    if (d->compare_mode) si.compareEnable = VK_TRUE, si.compareOp = gpu_compare_op(d->compare_func);
    if (border) {  /* nearest standard border colour (custom colours: to do) */
        const float *c = d->border;
        si.borderColor = c[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                         : c[0] + c[1] + c[2] > 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                                     : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    }
    static int log_samplers = -1;
    if (log_samplers < 0) log_samplers = getenv("YW4_SAMPLER_LOG") && atoi(getenv("YW4_SAMPLER_LOG"));
    if (log_samplers)  /* YW4_SAMPLER_LOG=1: each new sampler as the game set it */
        fprintf(stderr, "yw4: sampler %d: min %u mag %u wrap %u,%u lod %g..%g bias %g aniso %g compare %u\n", n,
                d->min_filter, d->mag_filter, d->wrap[0], d->wrap[1], d->lod_min, d->lod_max, d->lod_bias, d->max_aniso,
                d->compare_mode);
    cache[n].desc = *d, cache[n].aniso = af, cache[n].bias = ub;
    CHECK(vkCreateSampler(vk.device, &si, NULL, &cache[n].s));
    return cache[n++].s;
}

/* ================================================================== command lists */

static VkImageSubresourceRange target_range(const GpuImage *g, const NvnTextureView *v, int has_view) {
    VkImageSubresourceRange r = {g->aspect, 0, 1, 0, g->layers};
    if (has_view && v->setmask & 1) r.baseMipLevel = v->base_level;
    if (has_view && v->setmask & 2) r.baseArrayLayer = v->min_layer, r.layerCount = v->num_layers ? v->num_layers : 1;
    return r;
}

/* YW4_AB_TRACE=<from>-<to> (GPU frames): depth-only targets (shadow maps), their clears and draws, in order */
static int ab_trace_on(void) {
    static uint64_t from = 1, to;
    if (from == 1) {
        from = 0;
        const char *e = getenv("YW4_AB_TRACE");
        if (e) sscanf(e, "%" SCNu64 "-%" SCNu64, &from, &to);
    }
    uint64_t f = gpu_frames();
    return to && f >= from && f <= to;
}
static void ab_trace_depth(const GpuState *s, uint64_t exec, uint64_t at, const char *what) {
    if (!ab_trace_on() || !s->rt.depth || s->ncolor) return;
    uint32_t layer = s->rt.has_depth_view && s->rt.depth_view.setmask & 2 ? s->rt.depth_view.min_layer : 0;
    fprintf(stderr, "yw4: abtrace: frame %" PRIu64 " exec %#" PRIx64 " at %" PRIu64 ": %s into %#" PRIx64 "/%u, fs %016" PRIx64
            " (run %d)\n", gpu_frames(), exec, at, what, s->rt.depth->addr, layer,
            s->program ? s->program->stages[1].key : 0, gpu_ab_game);
}

/* Pipeline, binding, and render-target state commands (called with gpu_lock held). */
static inline void gpu_exec_state(VkCommandBuffer cb, GpuState *s, const CmdRec *r, uint64_t exec, uint64_t at) {
    switch (r->op) {
    case CMD_BIND_PROGRAM: s->program = (NvnProgram *)(uintptr_t)r->x[0]; break;
    case CMD_BIND_BLEND: memcpy(s->blend[r->extra[0] & 7], r->extra, 8); break;
    case CMD_BIND_COLOR: memcpy(s->color, r->extra, 4); break;
    case CMD_BIND_CHANNEL_MASK: memcpy(&s->channel_mask, r->extra, 4); break;
    case CMD_BIND_DEPTH_STENCIL: memcpy(s->depth_stencil, r->extra, 8); break;
    case CMD_BIND_POLYGON: memcpy(s->polygon, r->extra, 4); break;
    case CMD_BIND_MULTISAMPLE: break;  /* single-sampled for now */
    case CMD_BIND_VERTEX_ATTRIB:
        s->nattribs = r->x[0] < 16 ? (uint32_t)r->x[0] : 16;
        memcpy(s->attribs, r->extra, s->nattribs * 4);
        break;
    case CMD_BIND_VERTEX_STREAM:
        s->nstreams = r->x[0] < 16 ? (uint32_t)r->x[0] : 16;
        memcpy(s->streams, r->extra, s->nstreams * 8);
        break;
    case CMD_BIND_VERTEX_BUFFERS:  /* (index, address, size) */
        if (r->x[0] < 16) s->vbuf[r->x[0]] = (GpuRange){r->x[1], r->x[2]};
        break;
    case CMD_BIND_UNIFORM_BUFFERS:  /* (stage, index, address, size) */
        if (r->x[0] < STAGES && r->x[1] < UBOS) s->ubo[r->x[0]][r->x[1]] = (GpuRange){r->x[2], r->x[3]};
        break;
    case CMD_BIND_STORAGE_BUFFERS:
        if (r->x[0] < STAGES && r->x[1] < SSBOS) s->ssbo[r->x[0]][r->x[1]] = (GpuRange){r->x[2], r->x[3]};
        break;
    case CMD_BIND_TEXTURES:  /* (stage, index, handle) */
        if (r->x[0] < STAGES && r->x[1] < TEXTURES) s->tex[r->x[0]][r->x[1]] = r->x[2];
        break;
    case CMD_BIND_IMAGES:
        if (r->x[0] < STAGES && r->x[1] < TEXTURES) s->img[r->x[0]][r->x[1]] = r->x[2];
        break;
    case CMD_SET_TEXTURE_POOL:
    case CMD_SET_SAMPLER_POOL: {
        const NvnDescPool **p = r->op == CMD_SET_TEXTURE_POOL ? &s->tex_pool : &s->sampler_pool;
        if (*p != (const NvnDescPool *)(uintptr_t)r->x[0] && nvn_trace_texpool(UINT32_MAX) > 0)
            fprintf(stderr, "yw4: texpool: frame %" PRIu64 ": %s pool %p -> %p\n", gpu_frames(),
                    r->op == CMD_SET_TEXTURE_POOL ? "texture" : "sampler", (const void *)*p, (const void *)(uintptr_t)r->x[0]);
        *p = (const NvnDescPool *)(uintptr_t)r->x[0];
        break;
    }
    case CMD_SET_RENDER_TARGETS:
        gpu_end_rendering(cb, s);
        gpu_taa_targets_end(cb);  /* TAA: the G-buffer's motion, before the game reuses it */
        memcpy(&s->rt, r->extra, sizeof s->rt);
        render_targets_fix(&s->rt);  /* point at our own copies of the textures */
        s->ncolor = r->x[0] > 8 ? 8 : (int)r->x[0];
        s->targets_noted = 0;  /* noted at the first draw, with the state the game draws with */
        gpu_ab_targets(cb, s);
        gpu_passes_targets(cb, s);
        ab_trace_depth(s, exec, at, "targets");
        break;
    case CMD_SET_VIEWPORTS:  /* (x, y, w, h) */
        for (int i = 0; i < 4; i++) s->viewport[i] = (int32_t)r->x[i];
        s->have_viewport = 1;
        break;
    case CMD_SET_SCISSORS:
        for (int i = 0; i < 4; i++) s->scissor[i] = (int32_t)r->x[i];
        s->have_scissor = 1;
        break;
    case CMD_SET_DEPTH_RANGES: s->depth_range[0] = r->f[0], s->depth_range[1] = r->f[1]; break;
    case CMD_SET_BLEND_COLOR: memcpy(s->blend_color, r->extra, 16); break;
    case CMD_SET_STENCIL: {  /* (faces, value); x[6]: 0 reference, 1 write mask, 2 value mask */
        uint32_t *v = r->x[6] == 0 ? s->stencil_ref : r->x[6] == 1 ? s->stencil_mask : s->stencil_value_mask;
        if (r->x[0] & 1) v[0] = (uint32_t)r->x[1];
        if (r->x[0] & 2) v[1] = (uint32_t)r->x[1];
        break;
    }
    case CMD_SET_POLYGON_OFFSET: memcpy(s->polygon_offset, r->f, 12); break;
    case CMD_SET_RASTERIZER_DISCARD: s->rasterizer_discard = (int)r->x[0]; break;
    case CMD_SET_DEPTH_CLAMP: s->depth_clamp = (int)r->x[0]; break;
    }
}

/* Color and depth-stencil clear commands (called with gpu_lock held). */
static inline void gpu_exec_clear(VkCommandBuffer cb, GpuState *s, const CmdRec *r, uint64_t exec, uint64_t at) {
    if (r->op == CMD_CLEAR_COLOR) {  /* (index, colour, mask) */
        uint32_t i = (uint32_t)r->x[0];
        NvnTexture *t = i < (uint32_t)s->ncolor && i < 8 ? s->rt.color[i] : NULL;
        if (!t) return;
        if (gpu_watch_on()) gpu_watch_clear(t);
        gpu_end_rendering(cb, s);
        if ((r->x[2] & 0xF) != 0xF) {
            static int logged;
            if (!logged++)
                fprintf(stderr, "yw4: gpu: clear with channel mask %#x: whole texels for now\n", (unsigned)r->x[2]);
        }
        GpuImage *g = image_of(cb, t);
        VkClearColorValue color;
        memcpy(color.float32, r->extra, 16);
        VkImageSubresourceRange range = target_range(g, &s->rt.views[i], s->rt.has_view[i]);
        vkCmdClearColorImage(cb, g->image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
        full_barrier(cb);
    } else {  /* CMD_CLEAR_DEPTH_STENCIL: (depth in s0; depth mask, stencil, stencil mask in x1..x3) */
        ab_trace_depth(s, exec, at, "clear");
        NvnTexture *t = s->rt.depth;
        if (!t) return;
        gpu_end_rendering(cb, s);
        GpuImage *g = image_of(cb, t);
        VkImageSubresourceRange range = target_range(g, &s->rt.depth_view, s->rt.has_depth_view);
        range.aspectMask = 0;
        if (r->x[0] && g->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) range.aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
        if ((r->x[2] & 0xFF) && g->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) range.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
        if (!range.aspectMask) return;
        VkClearDepthStencilValue v = {.depth = r->f[0], .stencil = (uint32_t)r->x[1] & 0xFF};
        vkCmdClearDepthStencilImage(cb, g->image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &range);
        full_barrier(cb);
    }
}

/* Direct draw commands (CMD_DRAW_ARRAYS / CMD_DRAW_ELEMENTS); returns 1 if *at jumped for A/B replay. */
static inline int gpu_exec_draw(VkCommandBuffer cb, GpuState *s, const CmdRec *r, uint64_t exec, uint64_t *at) {
    ab_trace_depth(s, exec, *at, "draw");
    if (s->skip_next_draw) {  /* a game shadow draw ours replaces, kept for the A/B's second run */
        s->skip_next_draw = 0;
        return 0;
    }
    /* same-frame A/B of one screen-pass draw (YW4_AB_PASS=screen): a range of just this draw, run
     * again from the draw itself */
    int ab_draw = gpu_screen_ab_draw(s);
    char ab_name[16];  /* 'b' or 'e', then the pass's name for the log: the program */
    if (ab_draw) {
        snprintf(ab_name, sizeof ab_name, "bfs %06" PRIx64, s->program->stages[1].key >> 40);
        gpu_ab_marker(cb, s, ab_name, (uint32_t)strlen(ab_name), exec, *at, at);
        ab_name[0] = 'e';
    }
    if (!s->targets_noted) gpu_shadow_note_targets(s), s->targets_noted = 1;
    /* (primitive, type, count, ...) / (primitive, first, count, ...): count, and the instances */
    /* YW4_MASK_BREAKDOWN: the shadow mask's draw on a line of its own in the per-pass timer, by form */
    const char *mask_form = gpu_mask_breakdown_label(s);
    if (mask_form) gpu_passes_other(cb, mask_form, 0);
    gpu_passes_draw(s->program, r->x[2] * (r->op == CMD_DRAW_ELEMENTS ? (r->x[6] ? r->x[6] : 1) : (r->x[4] ? r->x[4] : 1)));
    gpu_draw(cb, s, r);
    if (mask_form) gpu_passes_other(cb, "(after the shadow mask)", 0);
    if (ab_draw && gpu_ab_marker(cb, s, ab_name, (uint32_t)strlen(ab_name), exec, *at + r->size, at)) return 1;
    return 0;
}

/* Native renderer pass command (CMD_NATIVE); returns 1 if *at jumped for A/B replay. */
static inline int gpu_exec_native(VkCommandBuffer cb, GpuState *s, const CmdRec *r, uint64_t exec, uint64_t *at) {
    {   /* YW4_AB_TRACE=<from>-<to>: in those GPU frames, the order the A/B's markers, our shadow passes and
         * the skipped game shadow draws run in (is our pass inside the compared range?) */
        static uint64_t tr_from = 1, tr_to;
        if (tr_from == 1) {
            tr_from = 0;
            const char *e = getenv("YW4_AB_TRACE");
            if (e) sscanf(e, "%" SCNu64 "-%" SCNu64, &tr_from, &tr_to);
        }
        uint64_t gf = gpu_frames();
        NvnNativePass fn = (NvnNativePass)(uintptr_t)r->x[0];
        if (gf >= tr_from && gf <= tr_to && tr_to) {
            if (fn == gpu_ab_native)
                fprintf(stderr, "yw4: abtrace: frame %" PRIu64 " exec %#" PRIx64 " at %" PRIu64 ": A/B marker %.*s (run %d)\n",
                        gf, (uint64_t)exec, (uint64_t)*at, (int)r->x[1], (const char *)r->extra, gpu_ab_game);
            else if (fn == gpu_shadow_pass) {
                const ShadowPass *sp;
                memcpy(&sp, r->extra, sizeof sp);
                fprintf(stderr, "yw4: abtrace: frame %" PRIu64 " exec %#" PRIx64 " at %" PRIu64 ": our shadow pass, %u draws"
                        " into %#" PRIx64 "/%u (run %d)\n", gf, (uint64_t)exec, (uint64_t)*at, sp ? sp->n : 0,
                        sp ? sp->depth_addr : 0, sp ? sp->depth_layer : 0, gpu_ab_game);
            } else if (fn == gpu_shadow_game_draw)
                fprintf(stderr, "yw4: abtrace: frame %" PRIu64 " exec %#" PRIx64 " at %" PRIu64 ": game draw marker (run %d)\n",
                        gf, (uint64_t)exec, (uint64_t)*at, gpu_ab_game);
        }
    }
    if ((NvnNativePass)(uintptr_t)r->x[0] == gpu_ab_native) {  /* same-frame A/B: may run a range again */
        if (gpu_ab_marker(cb, s, r->extra, (uint32_t)r->x[1], exec, *at + r->size, at)) return 1;
        return 0;
    }
    if ((NvnNativePass)(uintptr_t)r->x[0] == gpu_shadow_pass) {  /* our shadow pass: its own time */
        gpu_passes_other(cb, "our shadow pass", 0);
        gpu_shadow_pass(cb, s, r->extra, (uint32_t)r->x[1]);
        gpu_passes_targets(cb, s);
        return 0;
    }
    if ((NvnNativePass)(uintptr_t)r->x[0] == gpu_gbuffer_draw && s->skip_next_draw) {
        s->skip_next_draw = 0;  /* a game shadow draw ours replaces (in shadow layers they come in place) */
        return 0;
    }
    if ((NvnNativePass)(uintptr_t)r->x[0] == gpu_gbuffer_draw) {  /* a draw, in place */
        /* noted as the game's draws are: our shadow pass draws where a layer's draws went
         * (a cutscene's second shadow map), and a layer can be all in-place draws */
        if (!s->targets_noted) gpu_shadow_note_targets(s), s->targets_noted = 1;
        const GBufferDraw *d = (const GBufferDraw *)r->extra;
        gpu_passes_draw(s->program, (uint64_t)(d->index_count ? d->index_count : d->vertex_count) * (d->instances ? d->instances : 1));
    }
    ((NvnNativePass)(uintptr_t)r->x[0])(cb, s, r->extra, (uint32_t)r->x[1]);
    return 0;
}

/* Counter-report and conditional-rendering commands (called with gpu_lock held). */
static inline void gpu_exec_query(VkCommandBuffer cb, GpuState *s, const CmdRec *r) {
    if (r->op == CMD_REPORT_COUNTER) {  /* (counter, address): NVNcounterData {u64 value, u64 GPU ticks at 614.4 MHz} */
        static uint32_t logged;
        if (r->x[0] < 32 && !(logged & 1u << r->x[0])) {
            logged |= 1u << r->x[0];
            fprintf(stderr, "yw4: gpu: ReportCounter type %u (first use)\n", (unsigned)r->x[0]);
        }
        uint64_t *out = (uint64_t *)(uintptr_t)r->x[1];
        /* 1 = SAMPLES_PASSED: the value comes from an occlusion query, on the GPU (gpu_query.c) */
        if (r->x[0] == 1) gpu_query_report(cb, s, r->x[1]);
        else out[0] = 0;
        out[1] = (uint64_t)((unsigned __int128)(uint64_t)host_now_ns() * 384 / 625);
    } else {  /* CMD_SET_RENDER_ENABLE: (enable), or x[6] = 1: (mode, counter address) */
        if (!r->x[6] && !r->x[0]) {
            static int logged;
            if (!logged++)
                fprintf(stderr, "yw4: gpu: SetRenderEnable(false): not done, its draws are made (first use)\n");
        }
        gpu_query_render_enable(cb, s, r->x[6] ? (int)r->x[0] + 1 : 0, r->x[1]);
    }
}

void gpu_execute(uint64_t handle) {
    gpu_sample_start();
    gpu_phase_set(GPU_PHASE_OTHER);
    int64_t t0 = host_now_ns();
    host_lock(&gpu_lock);
    int64_t t1 = host_now_ns();
    gpu_in_work = 1;
    host_crumb("gpu_execute", handle, 0);
    VkCommandBuffer cb = begin();
    gpu_stall_add(STALL_LOCK, t1 - t0);
    gpu_stall_add(STALL_BEGIN, host_now_ns() - t1);
    full_barrier(cb);  /* after the previous submission, and the CPU's writes before it */
    /* GPU state belongs to the queue, not to a list: it carries over between submissions */
    static GpuState s;
    static int state_ready;
    if (!state_ready) gpu_state_init(&s), state_ready = 1;
    s.after_composite = 0;  /* ... except this: the UI follows the composite in the same list (gpu_draw.c) */
    uint64_t at = handle;
    static uint64_t exec;  /* which run of a list this is (gpu_ab.c) */
    exec++;
    int64_t tr = host_now_ns();
    gpu_phase_set(GPU_PHASE_RECORD);
    for (int n = 0;; n++) {
        const CmdRec *r = (const CmdRec *)(uintptr_t)at;
        if (r->op >= CMD_COUNT || r->size < sizeof(CmdRec) || r->size & 7 || n > 10000000) {
            fprintf(stderr, "yw4: gpu: command list %#" PRIx64 " is broken at %#" PRIx64 " (op %u, size %u)\n", handle,
                    at, r->op, r->size);
            yw4_exit(3, __FILE__, __LINE__);
        }
        host_crumb("cmd", r->op, at);  /* one store: see host_crumb */
        if (r->op == CMD_END) break;
        if (r->op == CMD_JUMP) {
            at = r->x[0];
            continue;
        }
        switch (r->op) {
        case CMD_CLEAR_COLOR:
        case CMD_CLEAR_DEPTH_STENCIL:
            gpu_exec_clear(cb, &s, r, exec, at);
            break;
        case CMD_DRAW_ARRAYS:
        case CMD_DRAW_ELEMENTS:
            if (gpu_exec_draw(cb, &s, r, exec, &at)) continue;
            break;
        case CMD_DRAW_ARRAYS_INDIRECT:
        case CMD_DRAW_ELEMENTS_INDIRECT:
        case CMD_DRAW_TRANSFORM_FEEDBACK: {
            static int logged;
            if (!logged++) fprintf(stderr, "yw4: gpu: indirect / transform feedback draws skipped for now\n");
            break;
        }
        case CMD_DISPATCH:
            gpu_passes_other(cb, "compute", s.program ? s.program->stages[5].key : 0);
            gpu_dispatch(cb, &s, r);
            gpu_passes_targets(cb, &s);
            break;
        case CMD_BARRIER:
            gpu_end_rendering(cb, &s);
            full_barrier(cb);
            break;
        case CMD_NATIVE:  /* a pass of our own renderer (decision 0024) */
            if (gpu_exec_native(cb, &s, r, exec, &at)) continue;
            break;
        case CMD_REPORT_COUNTER:
        case CMD_SET_RENDER_ENABLE:
            gpu_exec_query(cb, &s, r);
            break;
        default:
            gpu_exec_state(cb, &s, r, exec, at);
            break;
        }
        at += r->size;
    }
    gpu_stall_add(STALL_RECORD, host_now_ns() - tr);
    gpu_phase_set(GPU_PHASE_OTHER);
    host_crumb("end_rendering+flush", exec, 0);
    gpu_end_rendering(cb, &s);
    gpu_query_flush(cb, &s);
    host_crumb("submit", exec, 0);
    submit(cb);
    host_unlock(&gpu_lock);
    gpu_in_work = 0;
    gpu_stall_add(STALL_EXEC, host_now_ns() - t0);
}

/* ---- hitches: where a frame's time on the GPU thread went */

static int64_t stall_ns[STALL_KINDS];
static long stall_n[STALL_KINDS];
static int64_t thread_ns[STALL_KINDS];  /* the same, summed over the 600 frames of thread_report's lines */
static long thread_submits;

void gpu_stall_add(int kind, int64_t ns) {
    __atomic_add_fetch(&stall_ns[kind], ns, __ATOMIC_RELAXED);
    __atomic_add_fetch(&stall_n[kind], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&thread_ns[kind], ns, __ATOMIC_RELAXED);
    if (kind == STALL_SUBMIT) __atomic_add_fetch(&thread_submits, 1, __ATOMIC_RELAXED);
}

/* gpu_present, on the GPU thread: every 600 frames, the average frame's GPU-thread time by part, and how much of
 * the thread's CPU time was the kernel's (issue #30, 2026-11-27: on a RX 9060 XT under Linux 7.3 this thread was
 * 99% kernel time and ~45 ms a frame of "other"; this line says whether that is vkQueueSubmit, vkEndCommandBuffer,
 * the recording (page faults show there) or something else). */
static void thread_report(uint64_t frame) {
    static HostThreadUsage last;
    static int64_t last_t;
    static int have;
    if (frame % 600) return;
    int64_t ns[STALL_KINDS];
    for (int k = 0; k < STALL_KINDS; k++) ns[k] = __atomic_exchange_n(&thread_ns[k], 0, __ATOMIC_RELAXED);
    long nsub = __atomic_exchange_n(&thread_submits, 0, __ATOMIC_RELAXED);
    int np;
    double pool_mib = 0;
    host_lock(&pool_lock);
    np = npools;
    for (int i = 0; i < npools; i++) pool_mib += (double)pools[i]->size / (1 << 20);
    host_unlock(&pool_lock);
    HostThreadUsage u;
    int64_t now = host_now_ns();
    int ok = host_thread_usage(&u) == 0;
    if (have && ok) {
        double f = 600.0, wall = (double)(now - last_t) / 1e6;
        double user = (double)(u.user_ns - last.user_ns) / 1e6, sys = (double)(u.sys_ns - last.sys_ns) / 1e6;
        fprintf(stderr, "yw4: gpu thread: frames %" PRIu64 "-%" PRIu64 ", per frame: command lists %.2f ms (recording %.2f, "
                "of it images %.2f pipelines %.2f uploads %.2f GPU waits %.2f; end %.2f, vkQueueSubmit %.2f in %.1f submits, "
                "slowest %.2f), present %.2f, window present %.2f; CPU %.0f%% of %.0f ms: user %.2f ms, kernel %.2f ms; "
                "%d memory pools %s, %.0f MiB",
                frame - 600, frame, ns[STALL_EXEC] / 1e6 / f, ns[STALL_RECORD] / 1e6 / f, ns[STALL_IMAGE] / 1e6 / f,
                ns[STALL_PIPE] / 1e6 / f, ns[STALL_UPLOAD] / 1e6 / f, ns[STALL_WAIT] / 1e6 / f, ns[STALL_END] / 1e6 / f,
                ns[STALL_SUBMIT] / 1e6 / f, nsub / f, submit_max_thread / 1e6, ns[STALL_PRESENT] / 1e6 / f,
                ns[STALL_WINDOW] / 1e6 / f, wall > 0 ? (user + sys) * 100 / wall : 0, wall, user / f, sys / f, np,
                gpu_pool_import() ? "imported" : "NOT imported (copies)", pool_mib);
        if (u.minflt >= 0)
            fprintf(stderr, "; page faults %.1f (+%.2f from disk), context switches %.1f waited + %.1f preempted",
                    (u.minflt - last.minflt) / f, (u.majflt - last.majflt) / f, (u.nvcsw - last.nvcsw) / f,
                    (u.nivcsw - last.nivcsw) / f);
        fputc('\n', stderr);
    }
    if (ok) last = u, last_t = now, have = 1;
    submit_max_thread = 0;
    gpu_sample_report(frame);
}

/* ---- video memory (VK_EXT_memory_budget): this process's use of the device-local heaps and the budget the
 * driver gives it, sampled every present; every 600 frames a line with the peak since the last. */
static uint64_t vram_run_peak;  /* the whole run's peak, for gpu_crash_report */

static void vram_now(uint64_t *used, uint64_t *budget, uint64_t *size) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &b};
    vkGetPhysicalDeviceMemoryProperties2(vk.gpu, &p);
    *used = *budget = *size = 0;
    for (uint32_t i = 0; i < p.memoryProperties.memoryHeapCount; i++)
        if (p.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            *used += b.heapUsage[i], *budget += b.heapBudget[i], *size += p.memoryProperties.memoryHeaps[i].size;
}

static void vram_sample(uint64_t frame) {
    if (!vk.memory_budget) return;
    uint64_t used, budget, size;
    vram_now(&used, &budget, &size);
    static uint64_t peak;
    if (used > peak) peak = used;
    if (used > vram_run_peak) vram_run_peak = used;
    if (frame % 600) return;
    int nblocks = 0;
    VkDeviceSize in_blocks = 0;
    for (MemBlock *m = blocks; m; m = m->next) nblocks++, in_blocks += m->used;
    fprintf(stderr, "yw4: vram: %" PRIu64 " MiB used, peak %" PRIu64 " MiB since the last line, budget %" PRIu64 " MiB of %" PRIu64
            " MiB; image blocks %d x %u MiB (%" PRIu64 " MiB in use), de-tiling ring %u MiB\n",
            used >> 20, peak >> 20, budget >> 20, size >> 20, nblocks, IMAGE_BLOCK >> 20, (uint64_t)in_blocks >> 20,
            detile_ring ? DETILE_RING >> 20 : 0);
    peak = 0;
}

/* A GPU error that ends the game (gpu_fatal, a device lost at a submit): what a bug report needs next to it, in
 * one place (issue #14, 2026-11-16: an Intel HD 520 lost the device in the first cutscene, and the settings it
 * ran with had to be pieced together from the rest of the log). Only reads: no lock, nothing sent to the GPU. */
static void gpu_crash_report(VkResult r) {
    static int once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) return;
    if (r == VK_ERROR_DEVICE_LOST)
        fprintf(stderr, "yw4: gpu crash: the GPU stopped answering (device lost): its driver reset it. Often too much "
                        "work in one frame for this GPU (lower the settings below), or a driver fault.\n");
    char pic[400];
    gpu_picture_text(pic, sizeof pic);
    fprintf(stderr, "yw4: gpu crash: at frame %" PRIu64 "; %s\n", __atomic_load_n(&present_count, __ATOMIC_RELAXED), pic);
    char sh[600];
    shadow_summary_text(sh, sizeof sh);
    fprintf(stderr, "yw4: gpu crash: shadows: %s\n", sh);
    if (vk.memory_budget) {
        uint64_t used, budget, size;
        vram_now(&used, &budget, &size);
        fprintf(stderr, "yw4: gpu crash: video memory %" PRIu64 " MiB used (peak %" PRIu64 " MiB this run), budget %" PRIu64
                        " MiB of %" PRIu64 " MiB\n", used >> 20, vram_run_peak >> 20, budget >> 20, size >> 20);
    }
    if (ts_period_ns) {  /* the last frames' GPU time, newest first (they may be mid-update: a log figure) */
        char line[200];
        size_t n = 0;
        uint64_t last = __atomic_load_n(&present_count, __ATOMIC_RELAXED);
        for (uint64_t fr = last + 1, shown = 0; fr-- > 0 && fr + 32 > last && shown < 6;) {
            FrameTime f = frame_times[fr % 32];
            if (!f.used || f.frame != fr || n + 24 > sizeof line) continue;
            n += (size_t)snprintf(line + n, sizeof line - n, "%s%" PRIu64 ": %.1f", shown++ ? ", " : "", fr,
                                  (double)f.busy * ts_period_ns / 1e6);
        }
        if (n) fprintf(stderr, "yw4: gpu crash: GPU ms of the last frames (frame: ms): %s\n", line);
    }
}

/* gpu_present, at its end: a line when the frame's command lists and present took over YW4_STALL_MS (default
 * 50; 0 = never), with the share of each thing that can stall them. */
static void stall_report(uint64_t frame) {
    static int64_t limit = -1;
    if (limit < 0) limit = (getenv("YW4_STALL_MS") ? atoll(getenv("YW4_STALL_MS")) : 50) * 1000000;
    int64_t ns[STALL_KINDS];
    long n[STALL_KINDS];
    for (int k = 0; k < STALL_KINDS; k++)
        ns[k] = __atomic_exchange_n(&stall_ns[k], 0, __ATOMIC_RELAXED), n[k] = __atomic_exchange_n(&stall_n[k], 0, __ATOMIC_RELAXED);
    long busy = detile_busy, busy_bytes = detile_busy_bytes;
    detile_busy = detile_busy_bytes = 0;
    int64_t submit_max = submit_max_stall;
    submit_max_stall = 0;
    if (!limit || ns[STALL_EXEC] + ns[STALL_PRESENT] < limit) return;
    if (busy) fprintf(stderr, "yw4: stall: frame %" PRIu64 ": %ld textures (%ld MiB) found the de-tiling ring busy: on the CPU\n",
                      frame, busy, busy_bytes >> 20);
    /* what the parts don't explain (a new image's upload is inside images made, so uploads aren't taken off: other
     * includes re-uploads of changed textures; the command-buffer wait is one of the GPU waits) */
    double other = (ns[STALL_EXEC] + ns[STALL_PRESENT] - ns[STALL_LOCK] - ns[STALL_PIPE] - ns[STALL_IMAGE] -
                    ns[STALL_SHADER] - ns[STALL_WAIT]) / 1e6;
    yw4_event("stall", frame, "\"ms\":%.1f,\"where\":\"gpu thread\",\"pipelines\":%ld,\"pipelines_ms\":%.1f,\"images\":%ld,"
              "\"images_ms\":%.1f,\"gpu_wait_ms\":%.1f", (ns[STALL_EXEC] + ns[STALL_PRESENT]) / 1e6, (long)n[STALL_PIPE],
              ns[STALL_PIPE] / 1e6, (long)n[STALL_IMAGE], ns[STALL_IMAGE] / 1e6, ns[STALL_WAIT] / 1e6);
    fprintf(stderr, "yw4: stall: frame %" PRIu64 ": %.1f ms of GPU-thread work: %ld command lists %.1f ms, present %.1f; in them: "
            "waiting for the lock %.1f, waiting for the GPU %.1f (for a command buffer %.1f), %ld pipelines built %.1f, "
            "%ld shaders loaded %.1f, %ld images made %.1f with their uploads (%ld texture uploads %.1f), "
            "vkQueueSubmit %.1f (slowest %.1f), vkEndCommandBuffer %.1f, other %.1f\n",
            frame, (ns[STALL_EXEC] + ns[STALL_PRESENT]) / 1e6, n[STALL_EXEC], ns[STALL_EXEC] / 1e6,
            ns[STALL_PRESENT] / 1e6, ns[STALL_LOCK] / 1e6, ns[STALL_WAIT] / 1e6, ns[STALL_BEGIN] / 1e6, n[STALL_PIPE],
            ns[STALL_PIPE] / 1e6, n[STALL_SHADER], ns[STALL_SHADER] / 1e6, n[STALL_IMAGE], ns[STALL_IMAGE] / 1e6,
            n[STALL_UPLOAD], ns[STALL_UPLOAD] / 1e6, ns[STALL_SUBMIT] / 1e6, submit_max / 1e6, ns[STALL_END] / 1e6, other);
}

/* ================================================================== present */

/* YW4_DUMP_IMAGE=<guest addresses in hex, comma separated> (with YW4_DUMP_IMAGE_AT=<frame>): at
 * that frame, reads back every image at those addresses (depth, RGBA8, RGBA16F or R11G11B10F),
 * prints per layer the minimum, maximum and how much of it still holds the first texel's value
 * (red for colour), and writes work/dump/image_<addr>_<n>.pgm (scaled to its own range) and, for
 * colour, image_<addr>_<n>.rgbaf (u32 width, height, then RGBA floats). Images are reused within a
 * frame: this is the last thing drawn into them (YW4_CAPTURE_FS, gpu_draw.c, is mid-frame).
 * gpu_lock held. */
static int dump_request;
void gpu_request_dump(void) { __atomic_store_n(&dump_request, 1, __ATOMIC_RELEASE); }

static float dump_half(uint16_t h) {
    uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? 65504.0f : ldexpf((float)(m | 1024), (int)e - 25);
    return s ? -v : v;
}

/* an unsigned small float with a 5-bit exponent and mbits of mantissa (R11G11B10) */
static float dump_small(uint32_t v, int mbits) {
    uint32_t e = v >> mbits, m = v & ((1u << mbits) - 1);
    return e == 0 ? ldexpf((float)m, -14 - mbits) : e == 31 ? 65504.0f : ldexpf((float)(m | (1u << mbits)), (int)e - 15 - mbits);
}

static void dump_images(uint64_t frame) {
    int all = __atomic_exchange_n(&dump_request, 0, __ATOMIC_ACQ_REL);
    /* YW4_DUMP_IMAGE_AT may list several frames (comma separated): then the files get the frame
     * in their name (image_<addr>_f<frame>_<layer>), to compare frames of one run */
    static uint64_t want[16], at[8];
    static int nwant = -1, nat;
    if (nwant < 0) {
        nwant = 0;
        const char *a = getenv("YW4_DUMP_IMAGE");
        for (char *end; a && *a && nwant < 16; a = *end ? end + 1 : end) want[nwant++] = strtoull(a, &end, 16);
        a = getenv("YW4_DUMP_IMAGE_AT");
        for (char *end; a && *a && nat < 8; a = *end ? end + 1 : end) at[nat++] = strtoull(a, &end, 10);
        if (!nat) at[nat++] = 0;
    }
    int listed = 0;
    for (int i = 0; i < nat; i++) listed |= frame == at[i];
    if (!all && (!nwant || !listed)) return;
    char tag[24] = "";
    if (nat > 1) snprintf(tag, sizeof tag, "_f%" PRIu64, frame);
    for (int b = 0; b < IMAGE_BUCKETS; b++)
        for (GpuImage *g = images[b]; g; g = g->next) {
            int wanted = 0;
            for (int k = 0; k < nwant; k++) wanted |= g->key.addr == want[k];
            if (!all && !wanted) continue;
            if (all && (g->layers < 2 || !(g->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))) continue;
            uint64_t addr = g->key.addr;
            int depth = g->aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
            int half = g->format == VK_FORMAT_R16G16B16A16_SFLOAT, packed = g->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32;
            uint32_t bpp = depth ? (g->format == VK_FORMAT_D16_UNORM ? 2 : 4) : half ? 8 : 4;
            int d24 = g->format == VK_FORMAT_D24_UNORM_S8_UINT;
            if (depth && !d24 && g->format != VK_FORMAT_D32_SFLOAT && g->format != VK_FORMAT_D16_UNORM &&
                g->format != VK_FORMAT_D32_SFLOAT_S8_UINT) { fprintf(stderr, "yw4: image %#" PRIx64 ": depth format %d not dumped\n", addr, (int)g->format); continue; }
            if (!depth && !half && !packed && g->format != VK_FORMAT_R8G8B8A8_UNORM && g->format != VK_FORMAT_R8G8B8A8_SRGB) { fprintf(stderr, "yw4: image %#" PRIx64 ": format %d not dumped\n", addr, (int)g->format); continue; }
            size_t layer_bytes = (size_t)g->width * g->height * bpp, total = layer_bytes * g->layers;
            VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = total,
                                      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            VkBuffer buf;
            CHECK(vkCreateBuffer(vk.device, &bci, NULL, &buf));
            VkMemoryRequirements mr;
            vkGetBufferMemoryRequirements(vk.device, buf, &mr);
            VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                        .memoryTypeIndex = vk_memory_type(mr.memoryTypeBits,
                                                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
            VkDeviceMemory mem;
            CHECK(vkAllocateMemory(vk.device, &mai, NULL, &mem));
            CHECK(vkBindBufferMemory(vk.device, buf, mem, 0));
            VkCommandBuffer cb = begin();
            full_barrier(cb);
            VkBufferImageCopy cp = {.imageSubresource = {depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0,
                                                         g->layers},
                                    .imageExtent = {g->width, g->height, 1}};
            vkCmdCopyImageToBuffer(cb, g->image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &cp);
            full_barrier(cb);
            submit(cb);
            gpu_wait(gpu_submitted(), UINT64_MAX);
            void *p;
            CHECK(vkMapMemory(vk.device, mem, 0, VK_WHOLE_SIZE, 0, &p));
            for (uint32_t l = 0; l < g->layers; l++) {
                const uint8_t *src = (const uint8_t *)p + l * layer_bytes;
                size_t n = (size_t)g->width * g->height;
                double mn = 1e30, mx = -1e30;
                size_t same = 0;
                double first = 0;
                double *v = malloc(n * sizeof *v);
                if (!v) {  /* a debug dump: skip the layer rather than stop the game */
                    fprintf(stderr, "yw4: image %#" PRIx64 ": no memory (%zu MB) to dump layer %u\n", addr, n * sizeof *v >> 20, l);
                    continue;
                }
                for (size_t i = 0; i < n; i++) {
                    double x;
                    if (d24) x = (((const uint32_t *)src)[i] & 0xFFFFFF) / 16777215.0;
                    else if (depth && bpp == 4) x = ((const float *)src)[i];
                    else if (depth) x = ((const uint16_t *)src)[i] / 65535.0;
                    else if (half) x = dump_half(((const uint16_t *)src)[i * 4]);  /* red */
                    else if (packed) x = dump_small(((const uint32_t *)src)[i] & 0x7ff, 6);
                    else x = src[i * 4] / 255.0;  /* red */
                    v[i] = x;
                    if (x < mn) mn = x;
                    if (x > mx) mx = x;
                    if (i == 0) first = x;
                    same += x == first;
                }
                fprintf(stderr, "yw4: image %#" PRIx64 " frame %" PRIu64 " %ux%u format %d layer %u: min %g max %g, %.1f%% equal to the first texel (%g)\n",
                        addr, frame, g->width, g->height, (int)g->format, l, mn, mx, 100.0 * (double)same / (double)n, first);
                char path[256];
                snprintf(path, sizeof path, "work/dump/image_%" PRIx64 "%s_%u.pgm", addr, tag, l);
                FILE *f = fopen(path, "wb");
                if (f) {
                    fprintf(f, "P5\n%u %u\n255\n", g->width, g->height);
                    for (size_t i = 0; i < n; i++) {
                        double u = mx > mn ? (v[i] - mn) / (mx - mn) : 0;
                        fputc((int)(u * 255.0 + 0.5), f);
                    }
                    fclose(f);
                }
                if (depth) {  /* depth as raw floats, for tools */
                    snprintf(path, sizeof path, "work/dump/image_%" PRIx64 "%s_%u.depthf", addr, tag, l);
                    f = fopen(path, "wb");
                    if (f) {
                        fwrite(&g->width, 4, 1, f), fwrite(&g->height, 4, 1, f);
                        for (size_t i = 0; i < n; i++) {
                            float x = (float)v[i];
                            fwrite(&x, 4, 1, f);
                        }
                        fclose(f);
                    }
                }
                if (!depth) {  /* colour as raw RGBA floats, for tools */
                    snprintf(path, sizeof path, "work/dump/image_%" PRIx64 "%s_%u.rgbaf", addr, tag, l);
                    f = fopen(path, "wb");
                    if (f) {
                        fwrite(&g->width, 4, 1, f), fwrite(&g->height, 4, 1, f);
                        for (size_t i = 0; i < n * 4; i++) {
                            uint32_t w_ = packed ? ((const uint32_t *)src)[i / 4] : 0;
                            float x = half ? dump_half(((const uint16_t *)src)[i])
                                    : packed ? (i % 4 == 0 ? dump_small(w_ & 0x7ff, 6) : i % 4 == 1 ? dump_small((w_ >> 11) & 0x7ff, 6)
                                                : i % 4 == 2 ? dump_small(w_ >> 22, 5) : 1.0f)
                                    : src[i] / 255.0f;
                            fwrite(&x, 4, 1, f);
                        }
                        fclose(f);
                    }
                }
                free(v);
            }
            vkDestroyBuffer(vk.device, buf, NULL);
            vkFreeMemory(vk.device, mem, NULL);
        }
}

/* The textures presented lately: the game alternates two window images (widescreen's UI rule, gpu_draw.c). */
static uint64_t presented[4];

int gpu_is_presented(uint64_t addr) {
    for (int i = 0; i < 4; i++)
        if (addr && __atomic_load_n(&presented[i], __ATOMIC_RELAXED) == addr) return 1;
    return 0;
}

void gpu_present(NvnTexture *t, uint64_t frame, const int crop[4]) {
    gpu_phase_set(GPU_PHASE_PRESENT);
    int64_t present_t0 = host_now_ns();
    host_lock(&gpu_lock);
    gpu_in_work = 1;
    present_count++;
    gpu_upscale_begin(0, 0);  /* the scene's images are the 3D's again (upscaling) */
    scan_writes();
    if (present_count % 300 == 0) evict_images(300, 0);
    gpu_sizes_settle(present_count);
    {  /* YW4_TEST_GPU_CRASH_AT=<frame> (tests): ends the game there as a lost device would, to check the report */
        static long long crash_at = -2;
        if (crash_at == -2) crash_at = getenv("YW4_TEST_GPU_CRASH_AT") ? atoll(getenv("YW4_TEST_GPU_CRASH_AT")) : -1;
        if (crash_at >= 0 && present_count >= (uint64_t)crash_at)
            gpu_fatal("YW4_TEST_GPU_CRASH_AT (a test, not a real error)", VK_ERROR_DEVICE_LOST);
    }
    size_change_check();
    if (quick_evict_at && present_count >= quick_evict_at) {
        quick_evict_at = 0;
        evict_images(4, 1);
        destroy_some(INT_MAX);  /* the old size's targets go at once: video memory (a setting changed anyway) */
    }
    destroy_some(DESTROY_PER_FRAME);
    if (!gpu_is_presented(t->addr)) {
        static int next;
        __atomic_store_n(&presented[next++ % 4], t->addr, __ATOMIC_RELAXED);
    }
    GpuImage *g = image_find(t);
    if (!g) {  /* never drawn to: make it (black) */
        VkCommandBuffer cb = begin();
        g = image_of(cb, t);
        submit(cb);
    }
    g->last_frame = present_count;
    if (gpu_sharpen_ui() && gpu_sharpen()) {  /* SHARPEN TEXT AND MENUS (gpu_aa.c): before the captures, screenshots and frame generation */
        VkCommandBuffer cb = begin();
        gpu_sharpen_ui_present(cb, t);
        submit(cb);
    }
    if (gpu_capture_pending()) {
        gpu_wait(gpu_submitted(), UINT64_MAX);
        gpu_capture_flush();
    }
    if (gpu_ab_pending()) {
        gpu_wait(gpu_submitted(), UINT64_MAX);
        gpu_ab_flush();
    }
    if (gpu_post_pending()) {
        gpu_wait(gpu_submitted(), UINT64_MAX);
        gpu_post_flush();
    }
    dump_images(present_count);
    if (gpu_watch_on()) {  /* the minimap watch (gpu_watch.c): this frame's counts, its images on their way back */
        VkCommandBuffer cb = begin();
        gpu_watch_frame(cb, present_count);
        submit(cb);
        gpu_watch_submitted(gpu_submitted());
    }
    if (getenv("YW4_COMPUTE_TRACE")) {
        gpu_wait(gpu_submitted(), UINT64_MAX);
        gpu_compute_trace(present_count);
    }
    gpu_fg_test_switch(present_count);
    yw4_memscan_frame(present_count);  /* YW4_MEMSCAN (memscan.c, tests) */
    settings_test_at(present_count);
    settings_control_poll(present_count);  /* yw4_control.txt: settings changed live from outside (settings.c) */
    int fg_slot = -1;  /* frame generation (gpu_fg.c): the frames go to its pacing thread */
    if (gpu_fg()) {
        VkCommandBuffer cb = begin();
        fg_slot = gpu_fg_record(cb, g->image, g->format, g->width, g->height);
        submit(cb);
    }
    host_unlock(&gpu_lock);
    gpu_in_work = 0;
    gpu_stall_add(STALL_PRESENT, host_now_ns() - present_t0);  /* not the window's wait for the display */
    stall_report(present_count);
    thread_report(present_count);
    vram_sample(present_count);
    VkRect2D r = {{0, 0}, {g->width, g->height}};
    /* the crop, in the game's pixels: scaled with the window image (YW4_RES) */
    uint32_t cx = gpu_scaled(gpu_scaled(crop[0] > 0 ? (uint32_t)crop[0] : 0, g->scale_num, g->scale_den), g->wide_num,
                             g->wide_den);
    uint32_t cy = gpu_scaled(crop[1] > 0 ? (uint32_t)crop[1] : 0, g->scale_num, g->scale_den);
    uint32_t cw = gpu_scaled(gpu_scaled(crop[2] > 0 ? (uint32_t)crop[2] : 0, g->scale_num, g->scale_den), g->wide_num,
                             g->wide_den);
    uint32_t ch = gpu_scaled(crop[3] > 0 ? (uint32_t)crop[3] : 0, g->scale_num, g->scale_den);
    if (crop[2] > 0 && crop[3] > 0 && crop[0] >= 0 && crop[1] >= 0 && cx + cw <= g->width && cy + ch <= g->height)
        r = (VkRect2D){{(int32_t)cx, (int32_t)cy}, {cw, ch}};
    gpu_fg_note_present(g->format, g->width, g->height, r);
    gpu_aa_note_present(g->format, g->width, g->height, r);
    if (fg_slot >= 0) {
        gpu_fg_show(fg_slot, r, frame);
        return;
    }
    gpu_fg_drain();  /* frames it still has go first */
    gpu_phase_set(GPU_PHASE_WINDOW);
    int64_t wt0 = host_now_ns();
    window_present_image(g->image, g->format, r, frame);
    int64_t wt1 = host_now_ns();
    dlssg_frame_begin();  /* DLSS frame generation: the next frame starts (Reflex's sleep) */
    int64_t wt2 = host_now_ns();
    gpu_stall_add(STALL_WINDOW, wt2 - wt0);  /* thread_report only: the stall line has its own window line */
    gpu_phase_set(GPU_PHASE_OTHER);
    if (wt2 - wt0 > 30000000)  /* hitches outside the stall log: the window's present and Reflex's sleep */
        yw4_event("stall", present_count, "\"ms\":%.1f,\"where\":\"window present\"", (double)(wt2 - wt0) / 1e6);
    if (wt2 - wt0 > 30000000)
        fprintf(stderr, "yw4: stall: frame %" PRIu64 ": window present %.1f ms, Reflex sleep %.1f ms\n", present_count,
                (double)(wt1 - wt0) / 1e6, (double)(wt2 - wt1) / 1e6);
}
