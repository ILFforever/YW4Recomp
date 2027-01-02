/* hid: controllers (IHidServer, Switchbrew "HID_services"; decision 0014).
 *
 * The sdk's nn::hid reads input from a 0x40000-byte shared memory block the service keeps
 * up to date (Switchbrew "HID_Shared_Memory", the layout before system version 13.0, which
 * this sdk (7.3.2) reads), and sends settings and vibration through IPC.
 *
 * One controller is connected: a Pro Controller as player 1 (npad 0, full-key style). Its
 * state comes from the window (keyboard and gamepad, window_input) and is written by
 * yw4_hid_update, which the 60 Hz vsync thread calls. Each controller style has a LIFO of
 * 17 samples: a header (u64 unused, u64 count of entries 17, u64 tail index, u64 samples
 * stored), then entries {u64 sampling number, state}; the state of a npad is {u64 sampling
 * number, u64 buttons, s32 left x, y, s32 right x, y, u32 attributes, u32 reserved}.
 *
 * YW4_INPUT=<tick>:<buttons hex>:<ticks>,... holds buttons from a vsync tick on (60 per
 * second), for testing without a person at the keyboard.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamemenu.h"
#include "gbuffer.h"
#include "ipc_simple.h"
#include "kernel.h"
#include "savefs.h"
#include "settings.h"
#include "textin.h"
#include "window.h"

static uint64_t latest_buttons;
uint64_t hid_current_buttons(void) { return __atomic_load_n(&latest_buttons, __ATOMIC_ACQUIRE); }

#define HID_SHARED_MEMORY_SIZE 0x40000

/* Offsets in the shared memory (pre-13.0 layout) */
#define NPAD_BASE 0x9A00        /* 10 npad entries of 0x5000: ids 0-7, handheld, other */
#define NPAD_SIZE 0x5000
#define NPAD_STYLE 0x0          /* u32 style set: bit 0 full key (Pro Controller) */
#define NPAD_ASSIGNMENT 0x4     /* u32: 0 dual */
#define NPAD_FULL_KEY_COLOR 0x8 /* u32 attribute (0 ok), u32 main colour, u32 sub colour */
#define NPAD_FULL_KEY_LIFO 0x28
#define NPAD_DEVICE_TYPE 0x4188 /* u32: bit 0 full key */
#define NPAD_SYSTEM_PROPS 0x4190
#define NPAD_BATTERY 0x419C     /* u32 x3 */
#define LIFO_ENTRIES 17
#define LIFO_ENTRY_SIZE 0x30

static uint32_t shared_memory_handle;
static KSharedMemory *shared_memory;

static uint8_t *npad(int i) {
    return (uint8_t *)(uintptr_t)(shared_memory->guest_addr + NPAD_BASE + (uint64_t)i * NPAD_SIZE);
}

static void on_map(KSharedMemory *m) {
    (void)m;
    uint8_t *p = npad(0);
    *(uint32_t *)(p + NPAD_STYLE) = 1;  /* full key */
    *(uint32_t *)(p + NPAD_ASSIGNMENT) = 0;
    uint32_t color[3] = {0, 0xFF323232, 0xFF0F0F0F};  /* ok, dark grey body, black buttons */
    memcpy(p + NPAD_FULL_KEY_COLOR, color, sizeof color);
    *(uint32_t *)(p + NPAD_DEVICE_TYPE) = 1;  /* full key */
    /* system properties: ABXY oriented (11), Plus (13), Minus (14) and directional buttons (15) available */
    *(uint64_t *)(p + NPAD_SYSTEM_PROPS) = 1u << 11 | 1u << 13 | 1u << 14 | 1u << 15;
    for (int i = 0; i < 3; i++) *(uint32_t *)(p + NPAD_BATTERY + 4 * i) = 4;  /* full */
    *(uint64_t *)(p + NPAD_FULL_KEY_LIFO + 8) = LIFO_ENTRIES;
}

/* Scripted presses (YW4_INPUT) */
static uint64_t scripted(uint64_t tick) {
    static const char *spec;
    static int read;
    if (!read) spec = getenv("YW4_INPUT"), read = 1;
    uint64_t b = 0;
    for (const char *s = spec; s && *s;) {
        char *e;
        unsigned long long at = strtoull(s, &e, 10), mask = 0, len = 10;
        if (*e == ':') mask = strtoull(e + 1, &e, 16);
        if (*e == ':') len = strtoull(e + 1, &e, 10);
        if (tick >= at && tick < at + len) b |= mask;
        s = *e == ',' ? e + 1 : e;
        if (e == s && *s) break;
    }
    return b;
}

/* ---- Input recording and replay (YW4_RECORD=0 turns recording off; YW4_REPLAY=<file> plays one)
 *
 * Every change of the physical input (buttons, sticks) and every capture key (F9/F10/F11/F12) is
 * written, with the vsync tick (60 per second since start), to work/inputs/rec_<time>.txt:
 *     s <tick> <buttons hex> <lx> <ly> <rx> <ry>
 *     k <tick> <F9|F10|F11|F12|F6|F1|UP|DOWN|LEFT|RIGHT>  (the last four: the settings panel's keys)
 * A replay feeds the same states back at the same ticks (instead of the keyboard and gamepad)
 * and presses the same capture keys, so a route a person played can be run again by a script.
 * The game's loading times vary a little from run to run, so long routes can drift. A route played live drifts
 * unless it was recorded on the frame clock (YW4_FRAME_CLOCK, tools.dev.run --record): ticks are then presented
 * frames, and the file is a whole replay (rec_open).
 *     w <tick>   (written by hand) at that tick the replay waits for the 3D world: it presses A every 40 frames
 *                until the world has drawn for 60 frames in a row, then goes on, its later ticks moved by the wait.
 *                Loading a save runs on real time, so at an uncapped frame rate a fixed press can come too early
 *                and the run sits on "Finished loading diary save data!" (2026-11-18). */
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0777)
#endif
#include "host.h"

void gpu_request_trace(int draws);
void gpu_request_dump(void);
void shadow_toggle(void);

static FILE *rec_file;
static uint64_t rec_tick;  /* the tick of the latest update, for key notes from the window thread */
static HostLock rec_lock = HOST_LOCK_INIT;
static uint64_t replay_shift;  /* how far the replay's "w" waits moved its ticks (replay_state) */
int yw4_frame_clock_kept(void);  /* kernel.c: YW4_FRAME_CLOCK */

static void rec_open(void) {
    static int tried;
    if (tried) return;
    tried = 1;
    const char *on = getenv("YW4_RECORD");
    if (on && *on == '0') return;
    MKDIR("work");
    MKDIR("work/inputs");
    time_t now = time(NULL);
    struct tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char when[32], path[256];
    strftime(when, sizeof when, "%Y%m%d_%H%M%S", &tmv);
    snprintf(path, sizeof path, "work/inputs/rec_%s.txt", when);
    rec_file = fopen(path, "w");
    if (rec_file) fprintf(stderr, "yw4: recording input in %s\n", path);
    /* On the frame clock (YW4_FRAME_CLOCK) the recording is a replay of its own: the clock's step, then the replay this
     * run started with (it took the game to where the player took over), then the player's input, all in the
     * replay's ticks. tools.dev.run reads the step back from the first line. */
    if (rec_file && yw4_frame_clock_kept()) {
        const char *hz = getenv("YW4_REPLAY_HZ");
        fprintf(rec_file, "# frame clock hz %d\n", hz && atoi(hz) > 0 ? atoi(hz) : 60);
        const char *rp = getenv("YW4_REPLAY");
        FILE *in = rp && *rp ? fopen(rp, "r") : NULL;
        char line[2048];
        while (in && fgets(line, sizeof line, in)) {
            if (line[0] == '#') continue;
            line[strcspn(line, "\r\n")] = 0;
            if (line[0]) fprintf(rec_file, "%s\n", line);
        }
        if (in) fclose(in);
        fflush(rec_file);
    }
}

void yw4_hid_note_key(const char *name) {
    host_lock(&rec_lock);
    rec_open();
    if (rec_file) {
        fprintf(rec_file, "k %llu %s\n", (unsigned long long)rec_tick, name);
        fflush(rec_file);
    }
    host_unlock(&rec_lock);
}

/* text typed into an overlay field: "t <tick> <text>" (the text to the end of the line) */
void yw4_hid_note_text(const char *utf8) {
    host_lock(&rec_lock);
    rec_open();
    if (rec_file) {
        fprintf(rec_file, "t %llu ", (unsigned long long)rec_tick);
        for (const char *p = utf8; *p; p++) fputc(*p == '\n' || *p == '\r' ? ' ' : *p, rec_file);
        fputc('\n', rec_file);
        fflush(rec_file);
    }
    host_unlock(&rec_lock);
}

typedef struct {
    uint64_t tick, buttons;
    int32_t sticks[4];
} RecState;
typedef struct {
    uint64_t tick;
    char name[16];
    char *text;  /* a "t" line: typed text (name "TEXT") */
} RecKey;
static RecState *replay_states;
static RecKey *replay_keys;
static size_t n_states, n_keys, next_key;
static uint64_t *replay_waits;  /* "w" lines */
static size_t n_waits;
extern uint64_t yw4_world_frames;  /* perf.c */
static int replay_loaded;
int yw4_replay_done;  /* the replay has handed over to the player (its last line): kernel.c's frame clock stops */

/* Grows a replay array by one entry without losing the old block if memory runs out: 0 then (the caller stops
 * reading the file and keeps what it has). */
static int replay_grow(void **arr, size_t n, size_t elem) {
    void *g = realloc(*arr, (n + 1) * elem);
    if (!g) return 0;
    *arr = g;
    return 1;
}

static void replay_load(void) {
    replay_loaded = 1;
    const char *path = getenv("YW4_REPLAY");
    if (!path || !*path) return;
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "yw4: replay: cannot open %s\n", path);
        return;
    }
    char line[2048];
    int out_of_memory = 0;  /* a test tool: keep the lines read so far and say so */
    while (!out_of_memory && fgets(line, sizeof line, f)) {
        unsigned long long tick, buttons;
        int lx, ly, rx, ry, at = 0;
        char name[16];
        if (sscanf(line, "s %llu %llx %d %d %d %d", &tick, &buttons, &lx, &ly, &rx, &ry) == 6) {
            if (!replay_grow((void **)&replay_states, n_states, sizeof *replay_states)) { out_of_memory = 1; break; }
            replay_states[n_states++] = (RecState){tick, buttons, {lx, ly, rx, ry}};
        } else if (sscanf(line, "k %llu %15s", &tick, name) == 2) {
            if (!replay_grow((void **)&replay_keys, n_keys, sizeof *replay_keys)) { out_of_memory = 1; break; }
            replay_keys[n_keys].tick = tick;
            snprintf(replay_keys[n_keys].name, sizeof replay_keys[n_keys].name, "%s", name);
            replay_keys[n_keys].text = NULL;
            n_keys++;
        } else if (sscanf(line, "w %llu", &tick) == 1) {
            if (!replay_grow((void **)&replay_waits, n_waits, sizeof *replay_waits)) { out_of_memory = 1; break; }
            replay_waits[n_waits++] = tick;
        } else if (sscanf(line, "t %llu %n", &tick, &at) == 1 && at > 0) {  /* typed text, to the end of the line */
            line[strcspn(line, "\r\n")] = 0;
            if (!replay_grow((void **)&replay_keys, n_keys, sizeof *replay_keys)) { out_of_memory = 1; break; }
            replay_keys[n_keys].tick = tick;
            snprintf(replay_keys[n_keys].name, sizeof replay_keys[n_keys].name, "TEXT");
            size_t tl = strlen(line + at) + 1;  /* (strdup isn't C11) */
            if ((replay_keys[n_keys].text = malloc(tl))) memcpy(replay_keys[n_keys].text, line + at, tl);
            n_keys++;
        }
    }
    if (out_of_memory)
        fprintf(stderr, "yw4: replay: out of memory, using only the first %zu states and %zu key presses\n", n_states,
                n_keys);
    fclose(f);
    fprintf(stderr, "yw4: replay: %zu input states and %zu key presses from %s\n", n_states, n_keys, path);
    if (!n_states && !n_keys) __atomic_store_n(&yw4_replay_done, 1, __ATOMIC_RELEASE);  /* an empty file: nothing to time */
}

/* The state a replay gives at `tick`; 0 if there is no replay. */
static int replay_state(uint64_t tick, uint64_t *buttons, int32_t sticks[4]) {
    if (!replay_loaded) replay_load();
    if (!n_states && !n_keys) return 0;
    /* After the last line the player takes over (e.g. a replay that only loads the save), for good: the tick is
     * the presented frame until then and the 60 Hz vsync count after (kernel.c), which is lower when the game ran
     * faster than 60 frames/s, so the test below would hand the input back to the replay (2026-11-04: a replay at
     * 120 frames/s let one live read through, then the replay's last state held the input). */
    static int handed_over;
    if (handed_over) return 0;
    /* a "w" line: hold the replay's ticks there, pressing A, until the world is up (at most 10 minutes of frames) */
    static uint64_t wait_from;
    static size_t next_wait;
    uint64_t shift = replay_shift;
    if (next_wait < n_waits && tick - shift >= replay_waits[next_wait]) {
        if (!wait_from) wait_from = tick;
        if (__atomic_load_n(&yw4_world_frames, __ATOMIC_RELAXED) < 60 && tick - wait_from < 36000) {
            replay_shift = shift = tick - replay_waits[next_wait];
            /* A, but not once the world draws (it would talk to whoever stands there) */
            *buttons = !__atomic_load_n(&yw4_world_frames, __ATOMIC_RELAXED) && (tick - wait_from) % 40 >= 20 &&
                       (tick - wait_from) % 40 < 26;
            memset(sticks, 0, 4 * sizeof(int32_t));
            return 1;
        }
        fprintf(stderr, "yw4: replay: waited %llu frames at tick %llu for the world\n",
                (unsigned long long)(tick - wait_from), (unsigned long long)replay_waits[next_wait]);
        next_wait++, wait_from = 0;
    }
    tick -= shift;
    if (next_wait == n_waits && next_key == n_keys && (!n_states || tick > replay_states[n_states - 1].tick)) {
        if (!handed_over) {
            handed_over = 1;
            __atomic_store_n(&yw4_replay_done, 1, __ATOMIC_RELEASE);
            fprintf(stderr, "yw4: replay: finished at tick %llu, input is live\n", (unsigned long long)tick);
            /* YW4_REPLAY_EXIT=1: a test run ends with its replay instead of idling */
            const char *e = getenv("YW4_REPLAY_EXIT");
            if (e && atoi(e)) {
                fprintf(stderr, "yw4: replay: done, exiting (YW4_REPLAY_EXIT)\n");
                yw4_exit(0, __FILE__, __LINE__);
            }
        }
        return 0;
    }
    static size_t cur;
    while (cur + 1 < n_states && replay_states[cur + 1].tick <= tick) cur++;
    if (n_states && replay_states[cur].tick <= tick) {
        *buttons = replay_states[cur].buttons;
        memcpy(sticks, replay_states[cur].sticks, 4 * sizeof(int32_t));
    } else {
        *buttons = 0;
        memset(sticks, 0, 4 * sizeof(int32_t));
    }
    if (window_paused()) *buttons = 0, memset(sticks, 0, 4 * sizeof(int32_t));  /* as live input: held back */
    *buttons |= window_pause_buttons();  /* the overlay's pause presses Plus and A for the player in replays too */
    for (; next_key < n_keys && replay_keys[next_key].tick <= tick; next_key++) {
        const char *k = replay_keys[next_key].name;
        int cx, cy;
        fprintf(stderr, "yw4: replay: key %s at tick %llu\n", k, (unsigned long long)tick);
        if (!strcmp(k, "TEXT")) gamemenu_search_type(), textin_type(replay_keys[next_key].text ? replay_keys[next_key].text : "");
        else if (!strncmp(k, "T_", 2)) {  /* the typing keys (textin.h) */
            static const char *const ops[] = {
                "T_LEFT", "T_RIGHT", "T_HOME", "T_END", "T_BACK", "T_DEL", "T_DONE", "T_CLEAR",
                "T_SLEFT", "T_SRIGHT", "T_SHOME", "T_SEND", "T_ALL", "T_CUT", "T_COPY"
            };
            for (int i = 0; i < (int)(sizeof ops / sizeof *ops); i++)
                if (!strcmp(k, ops[i])) gamemenu_search_edit(i, 0) ? (void)0 : textin_edit(i), gamemenu_refresh();
        } else if (!strcmp(k, "F11")) gpu_request_trace(450);
        else if (!strcmp(k, "FULLSCR")) window_fullscreen_cycle();  /* F11 now (names are cut to 7 letters); "F11" in recordings is the trace */
        else if (!strcmp(k, "PAUSE")) window_pause_toggle();  /* the overlay's pause, as F4 */
        else if (!strcmp(k, "MENU")) gamemenu_toggle();  /* the in-game overlay, as Escape */
        else if (!strcmp(k, "M_SET")) gamemenu_open_page(GM_SETTINGS);  /* F1 with LEGACY MENUS off */
        else if (!strcmp(k, "M_CTRL")) gamemenu_open_page(GM_CONTROLS);  /* F2 */
        else if (!strcmp(k, "M_PERF")) gamemenu_open_page(GM_PERF);
        else if (!strcmp(k, "M_ONLINE")) gamemenu_open_page(GM_ONLINE);  /* F4 on the Ark Swap / Blasters pages */  /* the overlay's Overlay page (F3 before 2026-11-11) */
        else if (!strcmp(k, "M_ARK")) gamemenu_open_page(GM_ARKS);  /* F4 while Ark Scan waits */
        else if (!strcmp(k, "HUDCYC")) window_hud_cycle();  /* F3: the HUD off, compact, detailed */
        else if (!strcmp(k, "KV_PEEK")) gamemenu_peek_toggle();  /* F2 while playing: the keyboard card, not paused */
        else if (!strcmp(k, "KV_PREV")) gamemenu_peek_mode_step(-1);  /* its mode switch, back */
        else if (!strcmp(k, "KV_NEXT")) gamemenu_peek_mode_step(1);   /* on: a short press of View / Create / Minus */
        else if (!strcmp(k, "M_UP")) gamemenu_action(GM_UP);
        else if (!strcmp(k, "M_DOWN")) gamemenu_action(GM_DOWN);
        else if (!strcmp(k, "M_LEFT")) gamemenu_action(GM_LEFT);
        else if (!strcmp(k, "M_RIGHT")) gamemenu_action(GM_RIGHT);
        else if (!strcmp(k, "M_OK")) gamemenu_action(GM_ACCEPT);
        else if (!strcmp(k, "M_BACK")) gamemenu_action(GM_BACK);
        else if (!strcmp(k, "M_LEAVE")) gamemenu_action(GM_LEAVE);
        else if (!strcmp(k, "M_PREV")) gamemenu_action(GM_PREV);
        else if (!strcmp(k, "M_NEXT")) gamemenu_action(GM_NEXT);
        else if (!strcmp(k, "M_CLEAR")) gamemenu_action(GM_CLEAR);
        else if (!strcmp(k, "M_L2") || !strcmp(k, "M_R2")) gamemenu_action(k[2] == 'R' ? GM_R2 : GM_L2);  /* the Ark Book */
        else if (!strcmp(k, "M_ALT")) gamemenu_action(GM_ALT);  /* Preview (Settings), hide the bar (in it) */
        else if (!strcmp(k, "M_ERASE") || !strcmp(k, "M_DEL")) gamemenu_search_erase(k[2] == 'D');  /* Backspace, Delete on the Ark Book's search */
        else if (sscanf(k, "H_%d_%d", &cx, &cy) == 2) gamemenu_mouse((float)cx, (float)cy, 0);  /* the mouse over it */
        else if (sscanf(k, "C_%d_%d", &cx, &cy) == 2) gamemenu_mouse((float)cx, (float)cy, 1);  /* a click in the overlay, its units: 1600 x 900 */
        else if (!strcmp(k, "F10")) gpu_request_dump();
        else if (!strcmp(k, "F12")) window_request_screenshot();
        else if (!strcmp(k, "F9")) shadow_toggle();
        else if (!strcmp(k, "F6")) gbuffer_toggle();
        else if (!strcmp(k, "F1")) settings_legacy_show(0);  /* the settings panel, and its keys while open */
        else if (!strcmp(k, "F2")) settings_legacy_show(1);  /* its controls page */
        else if (!strcmp(k, "UP")) settings_legacy_action(SETTINGS_UP);
        else if (!strcmp(k, "DOWN")) settings_legacy_action(SETTINGS_DOWN);
        else if (!strcmp(k, "LEFT")) settings_legacy_action(SETTINGS_LEFT);
        else if (!strcmp(k, "RIGHT")) settings_legacy_action(SETTINGS_RIGHT);
        else if (!strcmp(k, "ENTER")) settings_legacy_action(SETTINGS_ACCEPT);
        else if (!strcmp(k, "DELETE")) settings_legacy_action(SETTINGS_CLEAR);
        else if (!strcmp(k, "PAGE")) settings_legacy_action(SETTINGS_PAGE);
    }
    return 1;
}

static int left_stick_pushed;
int yw4_hid_left_stick_pushed(void) { return __atomic_load_n(&left_stick_pushed, __ATOMIC_ACQUIRE); }

void yw4_hid_update(uint64_t tick) {
    KSharedMemory *m = __atomic_load_n(&shared_memory, __ATOMIC_ACQUIRE);
    if (!m || !__atomic_load_n(&m->guest_addr, __ATOMIC_ACQUIRE)) return;
    uint64_t buttons;
    int32_t sticks[4];
    int replayed = replay_state(tick, &buttons, sticks);
    /* on the frame clock, in the replay's ticks (after its waits), so the recording replays as it was played */
    rec_tick = yw4_frame_clock_kept() ? tick - replay_shift : tick;
    if (replayed) {
        window_input_read_replayed();  /* presses made for the player (pause, mouse menus) end after two reads */
    } else {
        window_input(&buttons, sticks);
        /* record changes of the physical input */
        static uint64_t last_buttons = ~0ull;
        static int32_t last_sticks[4];
        if (buttons != last_buttons || memcmp(sticks, last_sticks, sizeof last_sticks)) {
            host_lock(&rec_lock);
            rec_open();
            if (rec_file) {
                fprintf(rec_file, "s %llu %llx %d %d %d %d\n", (unsigned long long)rec_tick, (unsigned long long)buttons,
                        sticks[0], sticks[1], sticks[2], sticks[3]);
                fflush(rec_file);
            }
            host_unlock(&rec_lock);
            last_buttons = buttons;
            memcpy(last_sticks, sticks, sizeof last_sticks);
        }
    }
    buttons |= scripted(tick);
    /* the left stick as the game gets it (live or replayed), pushed past a quarter: run.c's UNTIL STOP */
    __atomic_store_n(&left_stick_pushed,
                     (int64_t)sticks[0] * sticks[0] + (int64_t)sticks[1] * sticks[1] > (int64_t)8192 * 8192,
                     __ATOMIC_RELEASE);
    /* the sticks' direction bits, as the hardware sets them past about half way */
    static const int dir[4][2] = {{16, 18}, {19, 17}, {20, 22}, {23, 21}};  /* (negative, positive) bits */
    for (int i = 0; i < 4; i++) {
        if (sticks[i] < -16384) buttons |= 1ull << dir[i][0];
        if (sticks[i] > 16384) buttons |= 1ull << dir[i][1];
    }
    __atomic_store_n(&latest_buttons, buttons, __ATOMIC_RELEASE);
    buttons = savefs_filter_buttons(buttons);  /* the Diary: no A on an empty save row (savefs.c) */
    uint8_t *lifo = npad(0) + NPAD_FULL_KEY_LIFO;
    uint64_t *head = (uint64_t *)lifo;  /* unused, entries, tail, count */
    static uint64_t sampling;
    sampling++;
    uint64_t tail = (head[2] + 1) % LIFO_ENTRIES;
    uint8_t *entry = lifo + 0x20 + tail * LIFO_ENTRY_SIZE;
    struct {
        uint64_t sampling, buttons;
        int32_t sticks[4];
        uint32_t attributes, reserved;
    } state = {sampling, buttons, {sticks[0], sticks[1], sticks[2], sticks[3]}, 1 /* connected */, 0};
    __atomic_store_n((uint64_t *)entry, sampling, __ATOMIC_RELAXED);
    memcpy(entry + 8, &state, sizeof state);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    if (head[3] < LIFO_ENTRIES) __atomic_store_n(&head[3], head[3] + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&head[2], tail, __ATOMIC_RELEASE);
}

static void applet_resource(Service *s, IpcRequest *req, IpcResponse *resp) {
    if (req->cmd == 0) {  /* GetSharedMemoryHandle */
        if (!shared_memory_handle) {
            KSharedMemory *m = yw4_shared_memory_new(HID_SHARED_MEMORY_SIZE, on_map, &shared_memory_handle);
            __atomic_store_n(&shared_memory, m, __ATOMIC_RELEASE);
        }
        resp->copy_handles[resp->ncopy++] = shared_memory_handle;
        return;
    }
    ipc_unimplemented(s, req, resp);
}

/* Vibration: routed to the active host controller (window_vibration, decision 0058). The game sends the Switch's
 * HD rumble values: two bands, each an amplitude and a frequency; window.c turns them into motor speeds. */
typedef struct {
    float amp_low;
    float freq_low;
    float amp_high;
    float freq_high;
} VibrationValue;

static float amp01(float a) { return a > 1.0f ? 1.0f : (a > 0.0f ? a : 0.0f); }  /* NaN -> 0 */

/* Player 1's devices (a pair of Joy-Cons is two): the stronger amplitude per band, and that band's frequency
 * weighted by amplitude. */
typedef struct {
    float al, fl, ah, fh, wl, wh;
} Mix;

static void mix_add(Mix *m, const VibrationValue *v) {
    float al = amp01(v->amp_low), ah = amp01(v->amp_high);
    if (al > m->al) m->al = al;
    if (ah > m->ah) m->ah = ah;
    if (al > 0.0f && v->freq_low > 0.0f) m->fl += al * v->freq_low, m->wl += al;
    if (ah > 0.0f && v->freq_high > 0.0f) m->fh += ah * v->freq_high, m->wh += ah;
}

static void mix_send(const Mix *m) {
    window_vibration(m->al, m->wl > 0.0f ? m->fl / m->wl : 160.0f, m->ah, m->wh > 0.0f ? m->fh / m->wh : 320.0f);
}

static void send_vibration_values(IpcRequest *req, IpcResponse *resp) {
    (void)resp;
    const IpcBuffer *b_h = req->nx >= 1 && req->x[0].size ? &req->x[0] : (req->na >= 1 ? &req->a[0] : NULL);
    const IpcBuffer *b_v = req->nx >= 2 && req->x[1].size ? &req->x[1] : (req->na >= 2 ? &req->a[1] : NULL);
    if (!b_h || !b_v || !b_h->addr || !b_v->addr) return;

    uint32_t n_h = (uint32_t)(b_h->size / sizeof(uint32_t));
    uint32_t n_v = (uint32_t)(b_v->size / sizeof(VibrationValue));
    uint32_t count = n_h < n_v ? n_h : n_v;
    if (!count) return;

    const uint32_t *handles = GPTR(b_h->addr);
    const VibrationValue *values = GPTR(b_v->addr);
    Mix m = {0};
    for (uint32_t i = 0; i < count; i++)
        if (((handles[i] >> 8) & 0xFF) == 0) mix_add(&m, &values[i]);  /* Player 1 only */
    mix_send(&m);
}

static void send_vibration_value(IpcRequest *req, IpcResponse *resp) {
    (void)resp;
    if (req->data_size < 20) return;
    uint32_t h = IPC_IN(uint32_t, 0);
    if (((h >> 8) & 0xFF) != 0) return;  /* Player 1 only */
    Mix m = {0};
    mix_add(&m, (const VibrationValue *)(req->data + 4));
    mix_send(&m);
}

static const SimpleCommand vibration_list_simple[] = {
    {0, SIMPLE_OK, 0, "ActivateVibrationDevice(handle)"},
};

static void vibration_list(Service *s, IpcRequest *req, IpcResponse *resp) {
    if (!IPC_SIMPLE(vibration_list_simple, req, resp)) ipc_unimplemented(s, req, resp);
}

static const SimpleCommand hid_simple[] = {
    {100, SIMPLE_OK, 0, "SetSupportedNpadStyleSet(style set, aruid)"},
    {102, SIMPLE_OK, 0, "SetSupportedNpadIdType(aruid, X: ids)"},
    {109, SIMPLE_OK, 0, "ActivateNpadWithRevision(revision, aruid)"},
};

void svc_hid(Service *s, IpcRequest *req, IpcResponse *resp) {
    if (req->cmd == 0) {  /* CreateAppletResource(aruid) -> IAppletResource */
        ipc_return_object(resp, ipc_service_new("hid:IAppletResource", applet_resource, NULL));
        return;
    }
    if (req->cmd == 201) {  /* SendVibrationValue(handle, value, aruid) */
        send_vibration_value(req, resp);
        return;
    }
    if (req->cmd == 203) {  /* CreateActiveVibrationDeviceList -> IActiveVibrationDeviceList */
        ipc_return_object(resp, ipc_service_new("hid:IActiveVibrationDeviceList", vibration_list, NULL));
        return;
    }
    if (req->cmd == 206) {  /* SendVibrationValues(aruid, X: handles, X: values) */
        send_vibration_values(req, resp);
        return;
    }
    if (req->cmd == 200) {  /* GetVibrationDeviceInfo(handle) -> {u32 type, u32 position} */
        uint32_t handle = IPC_IN(uint32_t, 0);  /* bytes: style, npad id, device index (0 left, 1 right) */
        IPC_OUT(uint32_t, 0) = 1;  /* linear resonant actuator, as in every Joy-Con and Pro Controller */
        IPC_OUT(uint32_t, 4) = (handle >> 16) & 0xFF;
        ipc_out_size(resp, 8);
        return;
    }
    if (!IPC_SIMPLE(hid_simple, req, resp)) ipc_unimplemented(s, req, resp);
}
