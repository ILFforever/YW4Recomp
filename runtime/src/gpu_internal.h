/* Shared by gpu.c (submissions, memory, images) and gpu_draw.c (shaders, pipelines, draws):
 * the draw path of decision 0021. */
#ifndef YW4_GPU_INTERNAL_H
#define YW4_GPU_INTERNAL_H

#include "gpu.h"
#include "c11_keywords.h"
#include "nvn.h"
#include "vk.h"

YW4_NORETURN void gpu_fatal(const char *what, VkResult r);
#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) gpu_fatal(#x, r_); } while (0)
YW4_NORETURN void gpu_stop(const char *fmt, ...);  /* something the draw path can't do yet */

/* ---- gpu.c: where a frame's time on the GPU thread went, logged when it is long (hitches; YW4_STALL_MS) */
enum { STALL_EXEC, STALL_LOCK, STALL_BEGIN, STALL_PIPE, STALL_IMAGE, STALL_UPLOAD, STALL_PRESENT, STALL_SHADER, STALL_WAIT,
       STALL_RECORD, STALL_END, STALL_SUBMIT, STALL_WINDOW, STALL_KINDS };
void gpu_stall_add(int kind, int64_t ns);
extern _Thread_local int gpu_in_work;  /* the GPU thread is executing or presenting: its gpu_waits are stalls */

/* ---- gpu_ab.c: same-frame A/B of a pass (YW4_AB_AT) */
typedef struct GpuState GpuState;
int gpu_ab_marker(VkCommandBuffer cb, GpuState *s, const void *data, uint32_t size, uint64_t exec, uint64_t next,
                  uint64_t *resume);
void gpu_ab_targets(VkCommandBuffer cb, GpuState *s);
/* gpu_draw.c: the per-pass timer's label for this draw if it is the shadow mask in YW4_MASK_BREAKDOWN, else NULL */
const char *gpu_mask_breakdown_label(const GpuState *s);
/* gpu_draw.c: is this draw one of the screen passes to compare (YW4_AB_PASS=screen, YW4_AB_FS)? */
int gpu_screen_ab_draw(const GpuState *s);
int gpu_ab_pending(void);
void gpu_ab_flush(void);

/* ---- gpu_watch.c: the minimap watch (YW4_MINIMAP_WATCH=1): what was drawn into the minimap's images and put on
 * screen each frame, and the images themselves read back; logs the frames it goes blank in */
typedef struct {
    const NvnTexture *tex;  /* NULL: the slot names no texture (the draw gets a dummy) */
    uint32_t slot;
    uint64_t handle;        /* the texture handle bound to the slot */
    int fresh;              /* made or uploaded for this very draw */
} GpuWatchTex;
typedef struct {
    uint8_t stage, slot;  /* 0 vertex, 1 fragment */
    uint64_t addr, size;
} GpuWatchBuf;
typedef struct {  /* the draw's own data, in the game's memory */
    uint64_t vb_addr, vb_size;  /* the first vertex stream the program reads */
    uint32_t first, stride;
    int stale;                  /* our video-memory copy of it was out of date before this draw */
    GpuWatchBuf cb[4];          /* constant buffers of the vertex and fragment programs */
    int ncb;
} GpuWatchData;
int gpu_watch_on(void);
void gpu_watch_clear(const NvnTexture *t);  /* a colour clear of t */
/* is this draw one the watch records: into a minimap image, or sampling one? */
int gpu_watch_wants(const GpuState *s, const GpuWatchTex *tex, int ntex);
/* a draw into s's targets by these programs, with its fragment program's textures */
void gpu_watch_draw(const GpuState *s, uint64_t vs, uint64_t fs, uint64_t verts, const GpuWatchTex *tex, int ntex,
                    const GpuWatchData *data);
void gpu_watch_frame(VkCommandBuffer cb, uint64_t frame);  /* gpu_present; then, cb submitted: */
void gpu_watch_submitted(uint64_t seq);

/* ---- gpu_passes.c: per-pass GPU timing (F5) */
void gpu_passes_begin(VkCommandBuffer cb, int slot);
void gpu_passes_end(VkCommandBuffer cb);
void gpu_passes_targets(VkCommandBuffer cb, const GpuState *s);
void gpu_passes_other(VkCommandBuffer cb, const char *what, uint64_t key);
void gpu_passes_draw(const NvnProgram *p, uint64_t vertices);  /* vertices (or indices) x instances */
void gpu_passes_collect(int slot);
void gpu_passes_note(int what);  /* 1 rendering ended, 2 a texture uploaded */

/* ---- gpu.c */

void full_barrier(VkCommandBuffer cb);
/* The copy ring (gpu.c, decision 0091): bytes the CPU writes for the command buffer being recorded, read by the GPU.
 * NULL: the ring can't give them (use another path). */
void *gpu_copy_alloc(VkDeviceSize size, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off);
void gpu_copy_ring_submitted(uint64_t seq);  /* submit(): a submission has been sent; marks the copies it may read */
extern uint64_t gpu_copy_gen;  /* the same, as a variable (the hot path) */
uint64_t gpu_copy_submission(void);  /* how many submissions have been sent so far (gpu_copy_ring_submitted counts them) */
/* Is f usable as a vertex input on this GPU? Logs each one that isn't, once, with `where` and the location: AMD's
 * Windows driver supports no 3-component 8- or 16-bit format for vertex input (NVIDIA all, Mesa emulates them),
 * and the game's formats reach Vulkan as they are (decision 0088's "also found"). Any thread. */
int gpu_vertex_format_ok(VkFormat f, const char *where, uint32_t loc);
uint64_t gpu_frames(void);  /* frames presented so far */

/* Is [addr, addr + size) inside one of the game's memory pools? (Reads on the CPU only.) */
int gpu_pool_has(uint64_t addr, uint64_t size);
/* A buffer the GPU can read and write that is the game's memory at [addr, addr + size): the imported pool buffer, or,
 * with YW4_POOL_IMPORT=0, a small import of just those pages (decision 0091). 0 if no pool holds it. Only for data
 * the GPU writes or that is read in place (storage buffers, occlusion counts): the hot readers copy instead. */
int gpu_buffer_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
/* Does the game's memory go to the GPU as imported pools (YW4_POOL_IMPORT=1)? Default 0 since 2.4.0: only copies and small imports. */
int gpu_pool_import(void);
/* `size` bytes the CPU writes and the GPU reads, alive until the current submission has run: the copy ring, else a
 * staging block. Never fails. align at most 256. */
void *gpu_copy_or_stage(VkDeviceSize size, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off);
/* Staging memory (host visible) alive until the current submission has run; never fails. */
void *gpu_stage(VkDeviceSize size, VkBuffer *buf, VkDeviceSize *off);
/* memcpy with streaming stores into the copy ring or a staging block (dst 16-byte aligned) */
void gpu_stream_copy(void *dst, const void *src, size_t n);
/* Geometry in video memory (YW4_VRAM_GEOMETRY): whether a vertex or index range needs copying,
 * the copy (outside rendering), and the range's copy if current, else the pool as gpu_buffer_at. */
int gpu_vram_geometry(void);
int gpu_geometry_needs_copy(uint64_t addr, uint64_t size);
void gpu_geometry_copy(VkCommandBuffer cb, uint64_t addr, uint64_t size);
int gpu_geometry_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
/* The range's copy in video memory if it has a current one. */
int gpu_geometry_arena_at(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off);
/* A range with no current copy in video memory, of which the draw reads the first `needed` bytes: a copy of those in
 * the copy ring (YW4_COPY_DYNAMIC), else the pool as gpu_buffer_at. */
int gpu_geometry_other(uint64_t addr, uint64_t size, uint64_t needed, VkBuffer *buf, VkDeviceSize *off);
int gpu_geometry_in_vram(uint64_t addr, uint64_t size);  /* 1 if that range has a current copy in video memory */

/* Per submission, freed when it completes: descriptor sets. */
VkDescriptorSet gpu_alloc_set(VkDescriptorSetLayout layout);

typedef struct GpuView GpuView;

/* What identifies a texture's image: where its texels are and how they are laid out. Two
 * NVN texture objects (or copies of one) with the same key share one image, as they share
 * the memory on the Switch. */
typedef struct {
    uint64_t addr;
    uint32_t format, target, width, height, depth, layers, levels, block_height_log2, block_depth_log2, linear;
    /* made larger by scale_num / scale_den (0 / 0: the game's size): the shadow maps (YW4_SHADOW_RES / panel,
     * res / 1024) and the screen-sized targets (YW4_RES / panel, height / 900) */
    uint32_t scale_num, scale_den;
    /* the width also times wide_num / wide_den (0 / 0: not): the screen-sized targets in another picture
     * shape than 16:9 (widescreen.c) */
    uint32_t wide_num, wide_den;
} ImageKey;

/* v made num / den times larger, rounded to the nearest whole pixel */
static inline uint32_t gpu_scaled(uint32_t v, uint32_t num, uint32_t den) {
    return (uint32_t)(((uint64_t)v * num + den / 2) / den);
}

typedef struct GpuImage GpuImage;
/* A small picture of the game's that we redrew larger (gpu_hd.c): its size, its levels one after the other. */
typedef struct {
    uint32_t width, height, levels;
    const unsigned char *data;
    size_t size;
} HdPicture;
/* ours for the texture as it is in the game's memory now, or NULL (YW4_HD_PICTURES=0: never) */
const HdPicture *gpu_hd_picture(const NvnTexture *t);
VkFormat gpu_hd_format(VkFormat f);  /* the image's format then, for the game's f */

struct GpuImage {
    GpuImage *next;           /* hash chain (gpu.c) */
    ImageKey key;
    uint64_t last_frame;      /* frame it was last used in, and the submission: for freeing */
    uint64_t last_seq;
    VkImage image;
    VkDeviceMemory mem;            /* its own allocation, or NULL: a slice of a shared block (gpu.c) */
    struct MemBlock *block;
    VkDeviceSize mem_off, mem_size;
    VkFormat format;
    VkImageAspectFlags aspect;
    uint32_t width, height, depth, layers, levels;
    uint32_t scale_num, scale_den;  /* width and height are the texture's times this (key's; 1 / 1 if none) */
    uint32_t wide_num, wide_den;    /* ... and the width also times this (key's; 1 / 1 if none) */
    GpuView *views;  /* cached image views */
    uint64_t uploaded_frame;  /* YW4_GPU_REUPLOAD: the frame it was last uploaded in */
    uint32_t upload_gen;      /* write generation (gpu.c) when it was last uploaded */
    uint32_t checked_gen;     /* ... when its pages were last found unchanged */
    uint32_t reg_gen;         /* the newest registration (NvnTexture.reg_gen) it was uploaded for */
    uint64_t sample;          /* hosts without write tracking, movie planes: a sample of the content uploaded */
    uint64_t print;           /* YW4_REUPLOAD_LOG: its storage's content when last uploaded */
    uint32_t flush_seen;      /* YW4_REUPLOAD_LOG: flush_count (gpu.c) when last uploaded */
    const HdPicture *hd;      /* a picture of ours in place of the texture's (gpu_hd.c), or NULL */
};

/* Effects resolution: t (a distance-blur image) keeps the game's size ratio (gpu.c). */
void gpu_keep_game_ratio(const NvnTexture *t);
/* t's image: made on first use, uploaded from the game's memory unless the GPU owns it. */
GpuImage *image_of(VkCommandBuffer cb, NvnTexture *t);
/* t's image if it exists (no upload, no creation). */
GpuImage *image_find(const NvnTexture *t);
/* Would image_of record a copy for t (make it, or upload it)? Not allowed while rendering. */
int gpu_needs_transfer(const NvnTexture *t);
VkFormat gpu_format(uint32_t nvn_format);
int gpu_format_alpha_one(uint32_t nvn_format);  /* RGBX-style: alpha reads as 1 */

/* A view of t for rendering (one level, the layers of v) or sampling (as `type`, through
 * v's format, levels, layers and swizzle). */
VkImageView gpu_render_view(VkCommandBuffer cb, NvnTexture *t, const NvnTextureView *v, int has_view, uint32_t *w,
                            uint32_t *h);
/* A storage view (imageStore) of level 0, layer 0; VK_NULL_HANDLE if the format can't be written that way. */
VkImageView gpu_storage_view(VkCommandBuffer cb, NvnTexture *t);
VkImageView gpu_sample_view(VkCommandBuffer cb, NvnTexture *t, const NvnTextureView *v, int has_view,
                            VkImageViewType type);
VkImageView gpu_dummy_view(VkCommandBuffer cb, VkImageViewType type);
VkSampler gpu_sampler(const NvnSamplerDesc *d);
/* The sampler being asked for is a 3D draw's, before the anti-aliasing point: it gets upscaling's mip bias. Set
 * per draw by the thread recording it (gpu_draw.c), 0 otherwise. */
extern _Thread_local int gpu_sampler_scene;

/* ---- gpu_draw.c: the state a command list builds up, and its draws */

typedef struct {
    uint64_t addr, size;
} GpuRange;

enum { STAGES = 6, UBOS = 16, SSBOS = 16, TEXTURES = 48 };

typedef struct GpuState {
    RenderTargets rt;
    int ncolor;
    int rendering;  /* inside vkCmdBeginRendering for rt */
    int targets_noted;  /* rt passed to gpu_shadow_note_targets since it was set */
    NvnProgram *program;
    uint8_t blend[8][8];
    uint8_t color[4];
    uint32_t channel_mask;
    uint8_t depth_stencil[8];
    uint8_t polygon[4];
    uint32_t attribs[16];
    uint32_t nattribs;
    uint32_t streams[16][2];  /* stride, divisor */
    uint32_t nstreams;
    GpuRange vbuf[16];
    GpuRange ubo[STAGES][UBOS], ssbo[STAGES][SSBOS];
    uint64_t tex[STAGES][TEXTURES], img[STAGES][TEXTURES];
    const NvnDescPool *tex_pool, *sampler_pool;
    int32_t viewport[4], scissor[4];
    int have_viewport, have_scissor;
    float depth_range[2];
    float blend_color[4];
    uint32_t stencil_ref[2], stencil_mask[2], stencil_value_mask[2];
    float polygon_offset[3];  /* factor, units, clamp */
    int rasterizer_discard, depth_clamp;
    int after_composite;  /* this command list drew the bloom composite: what follows (but the copy into the
                           * window's image) is the UI (gpu_draw.c) */
    int skip_next_draw;   /* the next draw is a game shadow draw ours replaces (gpu_shadow_game_draw, A/B runs) */
    int cond_mode;        /* SetRenderEnableConditional: 0 none, 1 draw if the two counter values at cond_addr are */
    uint64_t cond_addr;   /* equal, 2 if not equal (gpu_query.c) */
} GpuState;

/* ---- gpu_query.c: the game's occlusion queries and its draws conditional on them */
/* ReportCounter(SAMPLES_PASSED, addr): the first or second report of a pair. */
void gpu_query_report(VkCommandBuffer cb, GpuState *s, uint64_t addr);
/* SetRenderEnable (mode 0) / SetRenderEnableConditional (mode 1 or 2, as cond_mode). */
void gpu_query_render_enable(VkCommandBuffer cb, GpuState *s, int mode, uint64_t addr);
/* Around each draw call of the game's or in its place (rendering is on). */
void gpu_query_before_draw(VkCommandBuffer cb, GpuState *s);
void gpu_query_after_draw(VkCommandBuffer cb);
/* Before a draw of our own pass that stands for a game draw recorded under a condition (mode 0: none);
 * gpu_query_after_draw after it. */
void gpu_query_condition(VkCommandBuffer cb, int mode, uint64_t addr);
/* For gpu_end_rendering: just before and just after vkCmdEndRendering. */
void gpu_query_rendering_ends(VkCommandBuffer cb);
void gpu_query_rendering_ended(VkCommandBuffer cb);
/* Writes the counts that are due into the game's memory (ends rendering if it is on). */
void gpu_query_flush(VkCommandBuffer cb, GpuState *s);

void gpu_state_init(GpuState *s);
void gpu_end_rendering(VkCommandBuffer cb, GpuState *s);
/* For native passes (decision 0024): render into s's targets (their images made first,
 * rendering begun unless it is); the attachment formats and size; 0 if no target is set. */
int gpu_begin_targets(VkCommandBuffer cb, GpuState *s, VkFormat color[8], VkFormat *depth, uint32_t *w, uint32_t *h);
/* For native passes: the 2D texture a handle names in s's pools, sampled as a game draw's
 * binding would be. upload: make or upload its image now (outside rendering only), else fill
 * ii. 0: no such texture. */
int gpu_handle_texture(VkCommandBuffer cb, const GpuState *s, uint64_t handle, int upload, VkDescriptorImageInfo *ii);
int gpu_handle_sampler(const GpuState *s, uint64_t handle, NvnSamplerDesc *out);
/* Cull mode and front face from NVN polygon state bytes 0 and 1 (with the window origin's flip). */
void gpu_cull(VkCommandBuffer cb, uint8_t cull_mode, uint8_t front_face);
/* The pipelines' dynamic state from s (viewport, scissor, cull, depth, stencil, bias). */
void gpu_dynamic_state(VkCommandBuffer cb, const GpuState *s, VkFormat depth, uint32_t w, uint32_t h);
/* begin(): the command buffer has no dynamic state yet (gpu_dynamic_state sets only what changed). */
void gpu_dynamic_forget(void);
/* gpu_aa.c: anti-aliasing of the scene in s's first colour target, outside rendering (ends it). */
void gpu_aa_apply(VkCommandBuffer cb, GpuState *s);
/* SHARPEN TEXT AND MENUS (gpu_aa.c): the window image's UI sharpened at the present, and where the window shows
 * the presented image (for the 3D's copy before the UI). */
void gpu_sharpen_ui_present(VkCommandBuffer cb, NvnTexture *t);
void gpu_aa_note_present(VkFormat format, uint32_t w, uint32_t h, VkRect2D rect);
/* One of our shaders, compiled from runtime/shaders by the build (gpu_aa.c). */
VkShaderModule gpu_native_shader(const char *name);
/* TAA (gpu_aa.c): the shift in pixels for a 3D draw into a w x h target (0: none), and the draws' targets
 * (the G-buffer's motion target is noted, and copied when its targets change). */
int gpu_taa_jitter(uint32_t w, uint32_t h, float *jx, float *jy);  /* not for the UI: the caller checks */
int gpu_taa_clip_jitter(float *cx, float *cy);  /* the same shift in clip space, for passes rebuilding positions */
int gpu_scene_recent(void);  /* a 3D object drawn in the last 30 GPU frames (FSR frame generation steps aside without) */
void gpu_note_model_draw(void);  /* gpu_draw.c: a 3D object's draw, this frame */
void gpu_note_movie_draw(void);  /* gpu_draw.c: the movie program's draw, this frame (gpu_movie_screen, gpu.h) */
void gpu_taa_note_targets(const GpuState *s);
/* One of the textures presented lately (the window's images; gpu.c). */
int gpu_is_presented(uint64_t addr);
int gpu_zoom_step(uint32_t w, uint32_t h);
/* Upscaling: from the anti-aliasing point until the frame is shown, the scene image's address names a second,
 * output-sized image (the UI and the copy into the window image draw there); gpu_present ends it. */
void gpu_upscale_begin(uint64_t color, uint64_t depth);  /* the scene's colour and depth images; 0, 0 ends it */
int gpu_upscaled(const NvnTexture *t);
void gpu_upscale_drop(const NvnTexture *t);  /* a colour target drawn into before it: a 3D target again */
void gpu_upscale_also(const NvnTexture *t);  /* a colour target drawn into after the anti-aliasing point */
void gpu_taa_targets_end(VkCommandBuffer cb);
/* gpu_shadow.c: the first draw into s's targets since they were set; depth-only ones are
 * remembered with the state the game draws with, so a shadow pass can draw into its layer after
 * the game has moved on to another target. */
void gpu_shadow_note_targets(const GpuState *s);
/* A draw record: CMD_DRAW_ARRAYS or CMD_DRAW_ELEMENTS. */
void gpu_draw(VkCommandBuffer cb, GpuState *s, const CmdRec *r);
/* A CMD_DISPATCH record: runs the bound program's compute shader, then a full barrier. */
void gpu_dispatch(VkCommandBuffer cb, GpuState *s, const CmdRec *r);
/* YW4_COMPUTE_TRACE=n: every n frames, the inputs and results of the last dispatch of each compute shader. */
void gpu_compute_trace(uint64_t frame);
/* YW4_CAPTURE_FS: colour targets copied after chosen draws (gpu_draw.c). Pending copies are written
 * out by gpu_capture_flush once the GPU has finished them. */
int gpu_capture_pending(void);
void gpu_capture_flush(void);
/* Builds the pipelines listed in gpu_draw.c, and every pipeline the journal remembers from earlier runs, on
 * background threads at start-up (YW4_PREBUILD=0: off). */
void gpu_prebuild_start(void);
/* The pipeline cache on disk (gpu_pcache.c): pass gpu_pcache() to every vkCreate*Pipelines, call
 * gpu_pcache_built() after each build so the next save writes it. gpu_pcache_init comes before
 * gpu_prebuild_start: it decides whether the files of earlier runs are still good (decision 0063). */
void gpu_pcache_init(void);
/* Where the pipeline journal is kept (gpu_draw.c), NULL when it is off; gpu_pcache_init has already deleted one
 * made with another GPU, driver or set of shaders. */
const char *gpu_pcache_journal_path(void);
VkPipelineCache gpu_pcache(void);
void gpu_pcache_built(void);
void gpu_pcache_save(void);

static inline VkCompareOp gpu_compare_op(uint32_t f) {
    static const VkCompareOp ops[9] = {VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS,
                                       VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER,
                                       VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    return f < 9 ? ops[f] : VK_COMPARE_OP_ALWAYS;
}

#endif
