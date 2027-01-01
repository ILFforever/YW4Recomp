/* Loading screens: whether the game's loading screen (yw::CMenuLoading) is up, so DLSS, FSR, XeSS and frame
 * generation step aside for it (gpu_aa.c gpu_scene_recent, gpu_dlssg.cpp).
 *
 * The loading screen draws a 3D model (the running character), so "no 3D drawn lately" missed it: DLSS came back
 * in the middle of it and smeared the character (owner, 2026-12-03).
 *
 * CMenuLoading lives the whole game; its own vtable slot 3 (main+0x6c3920) runs once every frame, also in the world
 * (counted 2026-12-03: 60 calls per 60 frames before, during and after a loading screen; the class's other own
 * slots 0, 1, 2, 28, 32 ran 0-5 times). That function decides each frame whether the loading layer shows and keeps
 * the answer in the byte at +0x220 (it calls the show functions f_6c3f80 / f_6c4170 when it turns 1, the hide
 * function f_6c3dc0 when it turns 0). Measured on the owner's late-game save: 0 on the Diary, 1 from frame 2404 to
 * 2519 (the "LOADING" screen with the running character), 0 in the world.
 *
 * The hook at the function's entry reads the byte (last frame's answer: one frame late either way) and notes the
 * time; the loading screen is up while the byte read was 1 and the function ran less than a quarter second ago.
 * The object is never dereferenced outside the hook, so a freed object can't be read. */
#include <stdint.h>

#include "host.h"
#include "loading.h"
#include "yw4rt.h"

static int64_t seen_ns;  /* host time of the last call (0: never) */
static int shown;        /* the byte at that call */
static int64_t last_ns;  /* host time of the last call that had it set (0: never) */

int yw4_hook_loading_frame(CPUState *ctx) {
    __atomic_store_n(&shown, *(volatile uint8_t *)(uintptr_t)(ctx->x[0] + 0x220) != 0, __ATOMIC_RELAXED);
    int64_t now = host_now_ns();
    if (__atomic_load_n(&shown, __ATOMIC_RELAXED)) __atomic_store_n(&last_ns, now, __ATOMIC_RELAXED);
    __atomic_store_n(&seen_ns, now, __ATOMIC_RELEASE);
    return 0;
}

int loading_active(void) {
    int64_t t = __atomic_load_n(&seen_ns, __ATOMIC_ACQUIRE);
    return t && host_now_ns() - t < 250000000 && __atomic_load_n(&shown, __ATOMIC_RELAXED);
}

int loading_just_now(void) {
    int64_t t = __atomic_load_n(&last_ns, __ATOMIC_RELAXED);
    return loading_active() || (t && host_now_ns() - t < 1000000000);
}
