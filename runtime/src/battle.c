/* Battles: whether the game's battle scene is running, for the controls' battle set of keys (bindings.c).
 *
 * The battle scene is a yw::CSceneBattle (vtable main+0x14cbcf0, 18 functions). Of its own functions, four run
 * once every frame of a battle and none outside one (counted 2026-11-01 in the owner's battle: 600 calls per 600
 * frames, 0 before and after; two others ran once at its start). The hook on one of them notes the time; a
 * battle is on while that was less than a quarter second ago. The game's own code then runs as usual.
 * Blasters' missions are a yw::CSceneMultiPlay, a CSceneBattle with its own function in that slot (main+0x82ff80):
 * hooked the same way (2026-11-20). */
#include <stdint.h>
#include <stdio.h>

#include "battle.h"

uint64_t gpu_frames(void); /* gpu.c */
#include "host.h"
#include "yw4rt.h"

static int64_t last_frame_ns;

int yw4_hook_battle_frame(CPUState *ctx) {
    (void)ctx;
    __atomic_store_n(&last_frame_ns, host_now_ns(), __ATOMIC_RELEASE);
    return 0;
}

int battle_active(void) {
    int64_t t = __atomic_load_n(&last_frame_ns, __ATOMIC_ACQUIRE);
    return t && host_now_ns() - t < 250000000;
}

/* Blasters' missions (CSceneMultiPlay's frame, main+0x82ff80): a battle too, and noted apart (bindings.c: a button
 * with no battle key takes the field set's there) */
static int64_t busters_frame_ns;

int yw4_hook_busters_frame(CPUState *ctx) {
    int64_t now = host_now_ns();
    __atomic_store_n(&busters_frame_ns, now, __ATOMIC_RELEASE);
    __atomic_store_n(&last_frame_ns, now, __ATOMIC_RELEASE);
    (void)ctx;
    return 0;
}

int battle_busters(void) {
    int64_t t = __atomic_load_n(&busters_frame_ns, __ATOMIC_ACQUIRE);
    return t && host_now_ns() - t < 250000000;
}

/* The battle's stage. A CSceneBattle runs one yw::battlescene state at a time; each has its own class, and slot 3 of
 * its vtable runs every frame it is on. One hook on all of them reads the class from the object. */
static const struct { uint32_t vtable; int stage; const char *name; } stages[] = {
    {0x14cbdb8, BATTLE_INIT, "InitState"},          {0x14cbdf0, BATTLE_MAIN, "MainState"},
    {0x14cbe28, BATTLE_START_MENU, "StartMenuState"}, {0x14cbe60, BATTLE_STOPWATCH, "StopWatchingState"},
    {0x14cbe98, BATTLE_MENU, "MenuState"},          {0x14cbed0, BATTLE_EVENT, "EventState"},
    {0x14cbf08, BATTLE_END_EVENT, "EndEventState"}, {0x14cbf40, BATTLE_ESCAPE, "EscapeEventState"},
    {0x14cbf78, BATTLE_END, "EndState"},            {0x14cbfb0, BATTLE_GAME_OVER, "GameOverState"},
    {0x14cbfe8, BATTLE_RESULT, "ResultMenuState"},  {0x14cc020, BATTLE_RESULT, "SumoLoseResultMenu"},
};
static int stage_now;
static int64_t stage_ns;

int yw4_hook_battle_stage(CPUState *ctx) {
    uint64_t vt = ld64(ctx->x[0]) - yw4_image_base;
    for (size_t i = 0; i < sizeof stages / sizeof *stages; i++) {
        if (stages[i].vtable != vt) continue;
        if (__atomic_exchange_n(&stage_now, stages[i].stage, __ATOMIC_ACQ_REL) != stages[i].stage || !battle_stage())
            fprintf(stderr, "yw4: battle: %s (frame %llu)\n", stages[i].name, (unsigned long long)gpu_frames());
        __atomic_store_n(&stage_ns, host_now_ns(), __ATOMIC_RELEASE);
        break;
    }
    return 0;
}

int battle_stage(void) {
    int64_t t = __atomic_load_n(&stage_ns, __ATOMIC_ACQUIRE);
    return t && host_now_ns() - t < 250000000 ? __atomic_load_n(&stage_now, __ATOMIC_ACQUIRE) : 0;
}
