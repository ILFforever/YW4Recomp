/* The controls (bindings.h): a table of Switch inputs, each with two keyboard/mouse keys and one gamepad input,
 * read into the Switch controller state every time the window polls; the panel page that changes them;
 * the mouse turning the camera (hook inside f_846260); and the on-screen button icons following the bindings
 * and the device in use: keyboard and mouse, or a PlayStation, Xbox or Nintendo controller (hook on f_a8c3f0). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "battle.h"
#include "bindings.h"
#include "gaiji_create.h"
#include "host.h"
#include "mousemenu.h"
#include "pause.h"
#include "relay.h"
#include "run.h"
#include "savefs.h"
#include "settings.h"
#include "shortcutwheel.h"
#include "window.h"
#include "yw4fp.h"
#include "yw4load.h"
#include "yw4rt.h"

/* A gamepad input: a button (SDL_GamepadButton), a stick or trigger pushed one way, or a face button by its
 * name (PAD_FACE + 0..3: A, B, X, Y as printed on the connected controller: confirm on a PlayStation pad is
 * cross, on a Nintendo one the right button). */
enum { PAD_NONE = -1, PAD_AXIS = 100, PAD_FACE = 200 };
/* An input of ours that the game never sees (Run / Walk, run.c): read here, not sent as a Switch button */
enum { INPUT_OURS = -2 };
#define AXIS(a, positive) (PAD_AXIS + (a) * 2 + (positive))

typedef struct {
    const char *group, *name, *id;  /* id: the name in the settings file */
    int bit;                        /* the Switch button; -1 for a stick direction; INPUT_OURS for one of ours */
    int stick, sign;                /* the stick direction: 0 left x, 1 left y, 2 right x, 3 right y; +1/-1 */
    int keys[BIND_KEYS];            /* the starting binding: SDL_Scancode or MOUSE_BIND_* */
    int pad;
} Input;

/* Explicit indices shared by inputs[], battle_keys[], sets[][], and glyphs[].row so adding or reordering an input
 * cannot silently shift the parallel tables. IN_RUN stays last (RUN_INPUT). */
enum InputId {
    IN_A, IN_B, IN_X, IN_Y, IN_L, IN_R, IN_ZL, IN_ZR, IN_PLUS, IN_MINUS,
    IN_LS_PRESS, IN_RS_PRESS,
    IN_DPAD_UP, IN_DPAD_DOWN, IN_DPAD_LEFT, IN_DPAD_RIGHT,
    IN_LS_UP, IN_LS_DOWN, IN_LS_LEFT, IN_LS_RIGHT,
    IN_RS_UP, IN_RS_DOWN, IN_RS_LEFT, IN_RS_RIGHT,
    IN_SOUL,
    IN_RUN,
    NINPUTS
};

/* The starting keys are the owner's own (2026-11-13: "ship my keys as defaults"); the battle set's are below. */
static const Input inputs[NINPUTS] = {
    [IN_A] = {"BUTTONS", "A", "A", 0, 0, 0, {SDL_SCANCODE_E, SDL_SCANCODE_RETURN}, PAD_FACE + 0},
    [IN_B] = {"BUTTONS", "B", "B", 1, 0, 0, {SDL_SCANCODE_SPACE}, PAD_FACE + 1},
    [IN_X] = {"BUTTONS", "X", "X", 2, 0, 0, {SDL_SCANCODE_TAB}, PAD_FACE + 2},
    [IN_Y] = {"BUTTONS", "Y", "Y", 3, 0, 0, {SDL_SCANCODE_M}, PAD_FACE + 3},
    [IN_L] = {"BUTTONS", "L", "L", 6, 0, 0, {SDL_SCANCODE_1}, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    [IN_R] = {"BUTTONS", "R", "R", 7, 0, 0, {SDL_SCANCODE_3}, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    [IN_ZL] = {"BUTTONS", "ZL", "ZL", 8, 0, 0, {SDL_SCANCODE_Q}, AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1)},
    [IN_ZR] = {"BUTTONS", "ZR", "ZR", 9, 0, 0, {SDL_SCANCODE_F}, AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1)},
    [IN_PLUS] = {"BUTTONS", "PLUS", "PLUS", 10, 0, 0, {SDL_SCANCODE_P, SDL_SCANCODE_ESCAPE}, SDL_GAMEPAD_BUTTON_START},
    [IN_MINUS] = {"BUTTONS", "MINUS", "MINUS", 11, 0, 0, {SDL_SCANCODE_X}, SDL_GAMEPAD_BUTTON_BACK},
    /* Left Ctrl, not Left Shift, since Run took Shift (owner, 2026-11-18); older files move over in migrate_hints */
    [IN_LS_PRESS] = {"BUTTONS", "LEFT STICK PRESS", "LS_PRESS", 4, 0, 0, {SDL_SCANCODE_LCTRL}, SDL_GAMEPAD_BUTTON_LEFT_STICK},
    [IN_RS_PRESS] = {"BUTTONS", "RIGHT STICK PRESS", "RS_PRESS", 5, 0, 0, {0, SDL_SCANCODE_R}, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    [IN_DPAD_UP] = {"D-PAD", "UP", "DPAD_UP", 13, 0, 0, {SDL_SCANCODE_UP}, SDL_GAMEPAD_BUTTON_DPAD_UP},
    [IN_DPAD_DOWN] = {"D-PAD", "DOWN", "DPAD_DOWN", 15, 0, 0, {SDL_SCANCODE_DOWN}, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    [IN_DPAD_LEFT] = {"D-PAD", "LEFT", "DPAD_LEFT", 12, 0, 0, {SDL_SCANCODE_LEFT}, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    [IN_DPAD_RIGHT] = {"D-PAD", "RIGHT", "DPAD_RIGHT", 14, 0, 0, {SDL_SCANCODE_RIGHT}, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    /* SDL's stick y grows downwards, the Switch's upwards */
    [IN_LS_UP] = {"LEFT STICK", "UP", "LS_UP", -1, 1, 1, {SDL_SCANCODE_W}, AXIS(SDL_GAMEPAD_AXIS_LEFTY, 0)},
    [IN_LS_DOWN] = {"LEFT STICK", "DOWN", "LS_DOWN", -1, 1, -1, {SDL_SCANCODE_S}, AXIS(SDL_GAMEPAD_AXIS_LEFTY, 1)},
    [IN_LS_LEFT] = {"LEFT STICK", "LEFT", "LS_LEFT", -1, 0, -1, {SDL_SCANCODE_A}, AXIS(SDL_GAMEPAD_AXIS_LEFTX, 0)},
    [IN_LS_RIGHT] = {"LEFT STICK", "RIGHT", "LS_RIGHT", -1, 0, 1, {SDL_SCANCODE_D}, AXIS(SDL_GAMEPAD_AXIS_LEFTX, 1)},
    [IN_RS_UP] = {"RIGHT STICK", "UP", "RS_UP", -1, 3, 1, {SDL_SCANCODE_I}, AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 0)},
    [IN_RS_DOWN] = {"RIGHT STICK", "DOWN", "RS_DOWN", -1, 3, -1, {SDL_SCANCODE_K}, AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 1)},
    [IN_RS_LEFT] = {"RIGHT STICK", "LEFT", "RS_LEFT", -1, 2, -1, {SDL_SCANCODE_J}, AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 0)},
    [IN_RS_RIGHT] = {"RIGHT STICK", "RIGHT", "RS_RIGHT", -1, 2, 1, {SDL_SCANCODE_L}, AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 1)},
    /* ours: X and A pressed together in a fight, the game's own buttons for the Soultimate, on a key or a button, or
     * two or three buttons, of the player's choice (soul_read). Battles' only. */
    [IN_SOUL] = {"BUTTONS", "SOULTIMATE", "SOULTIMATE", INPUT_OURS, 0, 0, {0}, PAD_NONE},
    /* ours, the last (issue #18), shown on the Controls page's Running page (RUN_INPUT_ROW):
     * what it does follows the RUNNING mode (run.c). Left Shift; on a pad the left stick press, shared with Close
     * hints, every button having a job already (owner, 2026-11-18) */
    [IN_RUN] = {"BUTTONS", "RUN", "RUN", INPUT_OURS, 0, 0, {SDL_SCANCODE_LSHIFT}, SDL_GAMEPAD_BUTTON_LEFT_STICK},
};
_Static_assert(sizeof inputs / sizeof *inputs == NINPUTS, "inputs[] length must match InputId");
_Static_assert(IN_RUN == NINPUTS - 1, "IN_RUN must remain the last input");
/* The controls page's rows: the mouse's two sensitivities, its buttons (a page of their own in the overlay), the
 * shortcut wheel's On / Off (shortcutwheel.h), the vibration toggle, which set is shown, the inputs, the reset
 * row. */
enum { NMOUSE = 2,
       SENS_ROW = 0,
       MOUSE_ROW = SENS_ROW + NMOUSE,
       WHEEL_ROW = MOUSE_ROW + 1,
       RUMBLE_ROW = WHEEL_ROW + 1,
       LAYOUT_ROW = RUMBLE_ROW + 1,
       RUN_PAGE_ROW = LAYOUT_ROW + 1,  /* RUNNING: opens the page of the next three (owner, 2027-01-01) */
       RUN_INPUT = IN_RUN, OURS = 2,  /* and IN_SOUL */
       RUN_ROW = RUN_PAGE_ROW + 1,  /* the mode, then the Run key under it (owner, 2026-11-18) */
       RUN_INPUT_ROW = RUN_ROW + 1,
       B_ROW = RUN_INPUT_ROW + 1,  /* B BUTTON: jump and run, or jump only (issue #34) */
       SET_ROW = B_ROW + 1,
       SOUL_ROW = SET_ROW + 1,  /* the Soultimate's own button: battles' first row (owner, 2027-01-01) */
       FIRST_INPUT = SOUL_ROW + 1,
       NAMES_ROW = FIRST_INPUT + NINPUTS - OURS,  /* LIST SHOWS: what each button does, or its name */
       RESET_ROW = NAMES_ROW + 1, NROWS };
/* These number the rows; which are there now, and in what order, is rows_shown's: `row` is one of these, the callers'
 * row numbers are places in that list. */
static int edit_set;  /* the set the controls page shows and changes */
static int run_page;  /* the overlay shows the Running page: changed on the window's thread, read on the present's */
/* Two sets of keys: one while exploring, one in battles (battle.c says which), so a key can do one thing on the
 * field and another in a battle. The battle set starts as a copy of the exploring one, with mouse wheel up and
 * down bound to character selection (D-pad up and down); saved with a BATTLE_ prefix. */
enum { SET_FIELD, SET_BATTLE, NSETS };
/* The input a row binds, or -1 for a setting or the reset row. */
static int row_input(int r) {
    if (r == RUN_INPUT_ROW) return RUN_INPUT;
    if (r == SOUL_ROW) return IN_SOUL;
    return r >= FIRST_INPUT && r < NAMES_ROW ? r - FIRST_INPUT : -1;
}
/* The rows there now, in order; returns how many. The older F1 menu has no pages: the running rows are in its list, and
 * LIST SHOWS, which only the overlay follows, is not. */
static int rows_shown(int ids[NROWS]) {
    const int older = settings_legacy_open(), page = !older && __atomic_load_n(&run_page, __ATOMIC_RELAXED), battle = edit_set == SET_BATTLE;
    int n = 0;
    for (int r = 0; r < NROWS; r++) {
        const int running = r == RUN_ROW || r == RUN_INPUT_ROW || r == B_ROW;
        if (page ? !running : (running && !older) || (r == RUN_PAGE_ROW && older) || (r == NAMES_ROW && older) ||
                              (r == SOUL_ROW && !battle)) continue;
        ids[n++] = r;
    }
    return n;
}
static int place_of(int r, const int *ids, int n) {  /* its place in that list; the first when it isn't there */
    for (int i = 0; i < n; i++)
        if (ids[i] == r) return i;
    return 0;
}

typedef struct {
    int keys[BIND_KEYS];  /* SDL_Scancode or MOUSE_BIND_*, 0 for none */
    int pad;
} Bound;
static Bound sets[NSETS][NINPUTS];
/* sets and mouse_map are rebound on the window's thread (the controls page) and read on the game's (bindings_read,
 * the hint hook) and the present thread (the page, the overlay). This lock makes a rebind whole to them: held only
 * around copies and single writes, never over a call into another module. The startup fill (settings file, ready)
 * runs before those threads read. */
static HostLock sets_lock = HOST_LOCK_INIT;
#define bound (sets[edit_set])
/* the set an input's row on the page shows and changes: the Soultimate's is battles' in both */
static int row_set(int i) { return i == IN_SOUL ? SET_BATTLE : edit_set; }
static int bound_ready, battle_set_known;  /* the battle set was read from the settings file or copied */

/* The battle set's starting keys (the owner's battle set, 2026-11-13), indexed by InputId; the controller's
 * inputs are exploring's but for X and Y (battle_starting_set) */
static const int battle_keys[NINPUTS][BIND_KEYS] = {
    [IN_A] = {SDL_SCANCODE_E, SDL_SCANCODE_RETURN},
    [IN_B] = {SDL_SCANCODE_SPACE, SDL_SCANCODE_LSHIFT},
    [IN_X] = {SDL_SCANCODE_Q},
    [IN_Y] = {0, SDL_SCANCODE_U},                        /* and the left button: mouse_starting */
    [IN_L] = {0},                                        /* Blasters' missions: 2, keys_now */
    [IN_R] = {SDL_SCANCODE_E},
    [IN_ZL] = {0, SDL_SCANCODE_O},                       /* and the right button */
    [IN_ZR] = {SDL_SCANCODE_F},
    [IN_PLUS] = {SDL_SCANCODE_R, SDL_SCANCODE_P},
    [IN_MINUS] = {SDL_SCANCODE_C},
    [IN_LS_PRESS] = {SDL_SCANCODE_TAB},
    [IN_RS_PRESS] = {0},                                 /* the wheel press */
    [IN_DPAD_UP] = {SDL_SCANCODE_UP},                    /* and wheel up */
    [IN_DPAD_DOWN] = {SDL_SCANCODE_DOWN},                /* and wheel down */
    /* DPAD_LEFT, DPAD_RIGHT: the target switch through everyone, also on 1 and 3 (owner, 2026-11-20: "this is what I
     * wanted", replacing 1 / 3 on L / R from earlier that day) */
    [IN_DPAD_LEFT] = {SDL_SCANCODE_LEFT, SDL_SCANCODE_1},
    [IN_DPAD_RIGHT] = {SDL_SCANCODE_RIGHT, SDL_SCANCODE_3},
    [IN_LS_UP] = {SDL_SCANCODE_W}, [IN_LS_DOWN] = {SDL_SCANCODE_S},
    [IN_LS_LEFT] = {SDL_SCANCODE_A}, [IN_LS_RIGHT] = {SDL_SCANCODE_D},
    [IN_RS_UP] = {SDL_SCANCODE_I}, [IN_RS_DOWN] = {SDL_SCANCODE_K},
    [IN_RS_LEFT] = {SDL_SCANCODE_J}, [IN_RS_RIGHT] = {SDL_SCANCODE_L},
    [IN_SOUL] = {0},                                     /* X and A, the game's own */
    [IN_RUN] = {0},                                      /* the field's only */
};
_Static_assert(sizeof battle_keys / sizeof *battle_keys == NINPUTS, "battle_keys[] length must match InputId");

/* The mouse's own bindings (owner, 2026-11-13: the Mouse buttons page): in each set, the Switch input each part of
 * the mouse presses (an index of inputs[], -1 none), one each. Kept apart from an input's two keys, so binding the
 * mouse never pushes a key out. Only the usual parts (owner: no side buttons). Saved as MOUSE_LEFT=Y and so on. */
static const int mouse_code[BMOUSE_PARTS] = {MOUSE_BIND_LEFT, MOUSE_BIND_RIGHT, MOUSE_BIND_MIDDLE, MOUSE_BIND_WHEEL_UP,
                                             MOUSE_BIND_WHEEL_DOWN};
static const char *const mouse_save[BMOUSE_PARTS] = {"MOUSE_LEFT", "MOUSE_RIGHT", "MOUSE_MID", "MOUSE_WHEEL_UP",
                                                     "MOUSE_WHEEL_DOWN"};
static int mouse_map[NSETS][BMOUSE_PARTS];
static int mouse_part(int code) {  /* the part a MOUSE_BIND_* is, or -1 (the side buttons, a key) */
    for (int p = 0; p < BMOUSE_PARTS; p++)
        if (mouse_code[p] == code) return p;
    return -1;
}
static int input_by_id(const char *id) {
    for (int i = 0; i < NINPUTS; i++)
        if (!strcmp(inputs[i].id, id)) return i;
    return -1;
}
/* the starting mouse (the owner's, 2026-11-13): exploring, left interacts (A), right is the watch scan (ZL), the
 * wheel press scans, turning the wheel changes the minimap's size (R); battles, left attacks (Y), right aims (ZL),
 * the wheel press is the right stick press, the wheel picks the character (D-pad up and down) */
static void mouse_starting(int set) {
    static const char *const field[BMOUSE_PARTS] = {"A", "ZL", "RS_PRESS", "R", "R"};
    static const char *const battle[BMOUSE_PARTS] = {"Y", "ZL", "RS_PRESS", "DPAD_UP", "DPAD_DOWN"};
    for (int p = 0; p < BMOUSE_PARTS; p++) {
        const char *id = (set == SET_BATTLE ? battle : field)[p];
        mouse_map[set][p] = id ? input_by_id(id) : -1;
    }
}

static void battle_starting_set(void) {
    for (int i = 0; i < NINPUTS; i++) {
        for (int k = 0; k < BIND_KEYS; k++) sets[SET_BATTLE][i].keys[k] = battle_keys[i][k];
        sets[SET_BATTLE][i].pad = inputs[i].pad;
    }
    /* the owner's battle pad (2026-11-14): Y (attack) on the left face button, X on the top one, by place on every
     * pad (Xbox X / PlayStation square / Nintendo Y attacks); the rest as when exploring */
    sets[SET_BATTLE][input_by_id("X")].pad = SDL_GAMEPAD_BUTTON_NORTH;
    sets[SET_BATTLE][input_by_id("Y")].pad = SDL_GAMEPAD_BUTTON_WEST;
    mouse_starting(SET_BATTLE);
}

/* the battle row's COPY THE EXPLORING KEYS: the exploring set and its mouse, with the wheel on character selection */
static void copy_exploring_to_battle(void) {
    const Bound soul = sets[SET_BATTLE][IN_SOUL];  /* battles' only, its mouse part too: exploring has none to copy */
    unsigned soul_mouse = 0;
    for (int p = 0; p < BMOUSE_PARTS; p++) soul_mouse |= (unsigned)(mouse_map[SET_BATTLE][p] == IN_SOUL) << p;
    memcpy(sets[SET_BATTLE], sets[SET_FIELD], sizeof sets[SET_FIELD]);
    sets[SET_BATTLE][IN_SOUL] = soul;
    memcpy(mouse_map[SET_BATTLE], mouse_map[SET_FIELD], sizeof mouse_map[SET_FIELD]);
    mouse_map[SET_BATTLE][BMOUSE_WHEEL_UP] = input_by_id("DPAD_UP");
    mouse_map[SET_BATTLE][BMOUSE_WHEEL_DOWN] = input_by_id("DPAD_DOWN");
    for (int p = 0; p < BMOUSE_PARTS; p++)
        if (soul_mouse >> p & 1) mouse_map[SET_BATTLE][p] = IN_SOUL;
}

static void reset_set(int set) {
    if (set == SET_BATTLE) {
        battle_starting_set();
        return;
    }
    for (int i = 0; i < NINPUTS; i++) {
        for (int k = 0; k < BIND_KEYS; k++) sets[set][i].keys[k] = inputs[i].keys[k];
        sets[set][i].pad = inputs[i].pad;
    }
    mouse_starting(set);
}
static void reset(void) {
    for (int s = 0; s < NSETS; s++) reset_set(s);
    bound_ready = 1;
}
static void ready(void) {
    if (!bound_ready) reset();
}
/* A settings file from before Run (2026-11-18) has the left stick press (Close hints) on Left Shift, now Run's: the
 * exploring set's Left Shift on it moves to Left Ctrl, where Left Ctrl is bound to nothing else, so Shift runs and
 * hints still close. Files with a RUN line keep what the player chose. */
static int file_keys, file_run, hints_migrated;
static void migrate_hints(void) {
    if (hints_migrated || !file_keys || file_run) return;
    hints_migrated = 1;
    int ls = input_by_id("LS_PRESS");
    for (int i = 0; i < NINPUTS; i++)
        for (int k = 0; k < BIND_KEYS; k++)
            if (i != ls && sets[SET_FIELD][i].keys[k] == SDL_SCANCODE_LCTRL) return;  /* taken: the player's call */
    for (int k = 0; k < BIND_KEYS && ls >= 0; k++)
        if (sets[SET_FIELD][ls].keys[k] == SDL_SCANCODE_LSHIFT) {
            sets[SET_FIELD][ls].keys[k] = SDL_SCANCODE_LCTRL;
            fprintf(stderr, "yw4: controls: Close hints moved from Left Shift to Left Ctrl (Left Shift is now Run)\n");
        }
}

/* Keys added to the starting keys after players have saved theirs (YW4_KEYS_VERSION in the settings file): version 2
 * (2026-11-20) gives battles' D-pad left and right the keys 1 and 3 (the target switch through everyone). A battle
 * set from an older file gets each in an empty slot, only where that key does nothing else in battles; once, so a
 * player who takes it away later keeps it away. A battle set not in the file has the starting keys already. */
static int keys_version, battle_from_file;
static void migrate_target_keys(void) {
    if (keys_version >= 2) return;
    keys_version = 2;
    if (!battle_from_file) return;
    static const struct { const char *id; int key; } add[] = {{"DPAD_LEFT", SDL_SCANCODE_1}, {"DPAD_RIGHT", SDL_SCANCODE_3}};
    for (size_t a = 0; a < sizeof add / sizeof add[0]; a++) {
        int i = input_by_id(add[a].id), used = 0;
        for (int j = 0; i >= 0 && j < NINPUTS; j++)
            for (int m = 0; m < BIND_KEYS; m++) used |= sets[SET_BATTLE][j].keys[m] == add[a].key;
        if (i < 0 || used) continue;
        for (int k = 0; k < BIND_KEYS; k++)
            if (!sets[SET_BATTLE][i].keys[k]) {
                sets[SET_BATTLE][i].keys[k] = add[a].key;
                fprintf(stderr, "yw4: controls: battles: %s gets the key %s too (the new starting keys)\n", add[a].id,
                        add[a].key == SDL_SCANCODE_1 ? "1" : "3");
                break;
            }
    }
}

/* The first defaults (before 2026-10-27) went by the Switch's positions (A on the right button): in a file from then those
 * become the controller's own A, B, X, Y. Files since 2026-11-01 have battle keys, and there EAST is what the player chose, or
 * battles' own Y on WEST: turned into names at every start, they moved to other buttons (issue #50). */
static unsigned old_places;  /* the exploring set's face inputs the file has on their old default */
static void migrate_places(void) {
    if (!battle_from_file)
        for (int i = 0; i < 4; i++)
            if (old_places & 1u << i) sets[SET_FIELD][i].pad = PAD_FACE + i;
    old_places = 0;
}

/* After the settings file: a battle set it didn't have gets the battle set's starting keys. */
static void sets_ready(void) {
    ready();
    migrate_hints();
    migrate_target_keys();
    migrate_places();
    if (!battle_set_known) {
        battle_starting_set();
        battle_set_known = 1;
    }
}

/* The Controls page's keyboard view (gamemenu.c): the inputs a key or mouse button is bound to in a set (0 exploring,
 * 1 battles), as a mask of input numbers, and an input's name as in the settings file ("A", "LS_UP"). */
uint32_t bindings_key_inputs(int set, int key) {
    sets_ready();
    if (set < 0 || set >= NSETS || !key) return 0;
    int part = mouse_part(key);  /* a mouse part: its own binding */
    uint32_t m = 0;
    host_lock(&sets_lock);
    if (part >= 0) {
        m = mouse_map[set][part] >= 0 ? 1u << mouse_map[set][part] : 0;
    } else {
        for (int i = 0; i < NINPUTS && i < 32; i++)
            for (int k = 0; k < BIND_KEYS; k++)
                if (sets[set][i].keys[k] == key) m |= 1u << i;
    }
    host_unlock(&sets_lock);
    return m;
}

const char *bindings_input_id(int i) { return i >= 0 && i < NINPUTS ? inputs[i].id : ""; }

/* The controller view: the inputs a part of the pad (BPAD_*) is bound to in a set, as bindings_key_inputs; a face
 * button is the one at that place on the connected controller (resolve). And the keys of an input (k: 0, 1), for
 * the view's "the same on the keyboard". */
static int resolve(int pad);
uint32_t bindings_pad_inputs(int set, int part) {
    static const int buttons[] = {[BPAD_SOUTH] = SDL_GAMEPAD_BUTTON_SOUTH, [BPAD_EAST] = SDL_GAMEPAD_BUTTON_EAST,
                                  [BPAD_WEST] = SDL_GAMEPAD_BUTTON_WEST, [BPAD_NORTH] = SDL_GAMEPAD_BUTTON_NORTH,
                                  [BPAD_L1] = SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, [BPAD_R1] = SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
                                  [BPAD_L2] = AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1),
                                  [BPAD_R2] = AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1),
                                  [BPAD_BACK] = SDL_GAMEPAD_BUTTON_BACK, [BPAD_START] = SDL_GAMEPAD_BUTTON_START,
                                  [BPAD_L3] = SDL_GAMEPAD_BUTTON_LEFT_STICK, [BPAD_R3] = SDL_GAMEPAD_BUTTON_RIGHT_STICK};
    sets_ready();
    if (set < 0 || set >= NSETS || part < 0 || part > BPAD_RSTICK) return 0;
    uint32_t m = 0;
    int pads[32];  /* a copy, so the lock isn't held over the work below */
    host_lock(&sets_lock);
    for (int i = 0; i < NINPUTS && i < 32; i++) pads[i] = sets[set][i].pad;
    host_unlock(&sets_lock);
    for (int i = 0; i < NINPUTS && i < 32; i++) {
        int p = resolve(pads[i]), on;
        if (p == PAD_NONE) continue;
        int axis = p >= PAD_AXIS && p < PAD_FACE ? (p - PAD_AXIS) / 2 : -1;
        if (part == BPAD_DPAD) on = p >= SDL_GAMEPAD_BUTTON_DPAD_UP && p <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
        else if (part == BPAD_LSTICK) on = axis == SDL_GAMEPAD_AXIS_LEFTX || axis == SDL_GAMEPAD_AXIS_LEFTY;
        else if (part == BPAD_RSTICK) on = axis == SDL_GAMEPAD_AXIS_RIGHTX || axis == SDL_GAMEPAD_AXIS_RIGHTY;
        else on = p == buttons[part];
        if (on) m |= 1u << i;
    }
    return m;
}

static const char *key_name(int scancode);
const char *bindings_input_key(int set, int i, int k) {
    sets_ready();
    if (set < 0 || set >= NSETS || i < 0 || i >= NINPUTS || k < 0 || k >= BIND_KEYS) return NULL;
    host_lock(&sets_lock);
    int key = sets[set][i].keys[k];
    host_unlock(&sets_lock);
    return key ? key_name(key) : NULL;
}

/* ---- mouse sensitivity, left-right and up-down: the controls page's first rows, saved as YW4_MOUSE_SENS_X and
 * YW4_MOUSE_SENS_Y (the environment wins; YW4_MOUSE_SENS, the older single one, sets both) */

static const char *const sens_values[] = {"0.5", "0.75", "1.0", "1.25", "1.5", "2.0", "3.0"};
enum { NSENS = sizeof sens_values / sizeof *sens_values, SENS_DEFAULT = 2 };
static const char *const sens_env[2] = {"YW4_MOUSE_SENS_X", "YW4_MOUSE_SENS_Y"};
static int sens_choice[2] = {SENS_DEFAULT, SENS_DEFAULT}, sens_env_read;

/* The nearest choice to a value. */
static int sens_from(const char *value) {
    float v = (float)atof(value);
    int best = SENS_DEFAULT;
    for (int i = 0; i < NSENS; i++) {
        float d = v - (float)atof(sens_values[i]), b = v - (float)atof(sens_values[best]);
        if (d * d < b * b) best = i;
    }
    return best;
}

/* axis: 0 left-right, 1 up-down */
static int sens_index(int axis) {
    if (!sens_env_read) {
        sens_env_read = 1;
        const char *both = getenv("YW4_MOUSE_SENS");
        for (int a = 0; a < 2; a++) {
            const char *e = getenv(sens_env[a]);
            if (e && *e) sens_choice[a] = sens_from(e);
            else if (both && *both) sens_choice[a] = sens_from(both);
        }
    }
    return sens_choice[axis];
}

static float mouse_sens(int axis) { return 0.02f * (float)atof(sens_values[sens_index(axis)]); }

/* ---- gamepad inputs by name, for the settings file: the face buttons by position (south is B on a Switch
 * controller, A on an Xbox one), so a binding means the same button on any pad. The panel shows the
 * controller's own names (pad_label). */

static const struct {
    int pad;
    const char *name;
} pad_names[] = {
    {SDL_GAMEPAD_BUTTON_SOUTH, "SOUTH"}, {SDL_GAMEPAD_BUTTON_EAST, "EAST"}, {SDL_GAMEPAD_BUTTON_WEST, "WEST"},
    {SDL_GAMEPAD_BUTTON_NORTH, "NORTH"}, {SDL_GAMEPAD_BUTTON_BACK, "BACK/MINUS"},
    {SDL_GAMEPAD_BUTTON_GUIDE, "HOME"}, {SDL_GAMEPAD_BUTTON_START, "START/PLUS"},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK, "L STICK PRESS"}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, "R STICK PRESS"},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "L SHOULDER"}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "R SHOULDER"},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, "D-PAD UP"}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, "D-PAD DOWN"},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, "D-PAD LEFT"}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "D-PAD RIGHT"},
    {SDL_GAMEPAD_BUTTON_MISC1, "SHARE"}, {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, "R PADDLE 1"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, "L PADDLE 1"}, {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, "R PADDLE 2"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, "L PADDLE 2"}, {SDL_GAMEPAD_BUTTON_TOUCHPAD, "TOUCHPAD"},
    /* extra buttons some pads have: one missing here was saved as "?", which reads as none */
    {SDL_GAMEPAD_BUTTON_MISC2, "MISC 2"}, {SDL_GAMEPAD_BUTTON_MISC3, "MISC 3"}, {SDL_GAMEPAD_BUTTON_MISC4, "MISC 4"},
    {SDL_GAMEPAD_BUTTON_MISC5, "MISC 5"}, {SDL_GAMEPAD_BUTTON_MISC6, "MISC 6"},
    {AXIS(SDL_GAMEPAD_AXIS_LEFTX, 0), "L STICK LEFT"}, {AXIS(SDL_GAMEPAD_AXIS_LEFTX, 1), "L STICK RIGHT"},
    {AXIS(SDL_GAMEPAD_AXIS_LEFTY, 0), "L STICK UP"}, {AXIS(SDL_GAMEPAD_AXIS_LEFTY, 1), "L STICK DOWN"},
    {AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 0), "R STICK LEFT"}, {AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 1), "R STICK RIGHT"},
    {AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 0), "R STICK UP"}, {AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 1), "R STICK DOWN"},
    {AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1), "L TRIGGER"}, {AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1), "R TRIGGER"},
    {PAD_FACE + 0, "A BUTTON"}, {PAD_FACE + 1, "B BUTTON"}, {PAD_FACE + 2, "X BUTTON"}, {PAD_FACE + 3, "Y BUTTON"},
};

/* The Soultimate's controller binding can be two or three buttons held together: a number of its own, a button in
 * each of its three low bytes (0xff: none). combo_part: the n-th button of any binding, PAD_NONE past its last. */
enum { COMBO = 1 << 30, COMBO_PARTS = 3 };
static int combo_part(int pad, int n) {
    if (pad < COMBO) return n ? PAD_NONE : pad;
    const int p = pad >> 8 * n & 0xff;
    return p == 0xff ? PAD_NONE : p;
}
static int combo_of(const int *parts, int n) {
    if (n < 2) return n ? parts[0] : PAD_NONE;
    int pad = COMBO;
    for (int i = 0; i < COMBO_PARTS; i++) pad |= (i < n ? parts[i] : 0xff) << 8 * i;
    return pad;
}
/* The buttons it can have: not the sticks' directions, nor Back, Start and the others the overlay uses. */
static int combo_takes(int pad) {
    return (pad >= SDL_GAMEPAD_BUTTON_SOUTH && pad <= SDL_GAMEPAD_BUTTON_NORTH) ||
           (pad >= SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1 && pad <= SDL_GAMEPAD_BUTTON_LEFT_PADDLE2) ||
           (pad >= SDL_GAMEPAD_BUTTON_LEFT_STICK && pad <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) ||
           pad == AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1) || pad == AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1);
}

static const char *pad_name(int pad) {
    for (size_t i = 0; i < sizeof pad_names / sizeof *pad_names; i++)
        if (pad_names[i].pad == pad) return pad_names[i].name;
    return pad == PAD_NONE ? "-" : "?";
}
/* What the connected controller prints on its buttons (the settings file keeps the position names above). */
enum { STYLE_XBOX, STYLE_PLAYSTATION, STYLE_NINTENDO };
static int pad_style;           /* the connected controller's (bindings_read); Xbox names when there is none */
static int ps_model = 5;        /* the PlayStation pad last connected: 3, 4, 5 (a DualSense when none was) */
static int xbox360;             /* the Xbox-style pad last connected reports as an Xbox 360 one (Back, Start) */
static int using_pad, had_pad;  /* 1 after a gamepad connection or input, 0 after a key or mouse input */
/* pad_style, ps_model, xbox360 and using_pad are written on the game's thread (bindings_read, the mouse look hook) and
 * the window's (the controls page), and read on the present and GPU threads: independent flags, so relaxed. */
#define FLAG_GET(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define FLAG_SET(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
/* CONTROLLER NINTENDO ICONS (YW4_NINTENDO_LAYOUT): a pad that reports as an Xbox one gets the Switch's button icons
 * and names. Switch-style pads in their X-input mode report as a Microsoft Xbox 360 pad (vendor 045e, product 028e;
 * tools/dev/padtest), so nothing tells them apart: the player says so here. The buttons keep their places (owner,
 * 2026-11-13: swap the hints, not the buttons): the bottom one still confirms, and its hint shows the B printed on
 * it. pad_style stays what the pad reports (which button does what); hint_style is what the icons follow. */
static int nintendo_layout;
/* LIST SHOWS (YW4_CONTROLS_ACTIONS; owner, 2027-01-01): the overlay's Controls table names a row by what its button does
 * in the set shown (1, to start) or by the Switch button (0). Changed on the window's thread, read on the present's. */
static int list_actions = 1;
int bindings_list_actions(void) { return FLAG_GET(list_actions); }
static int is_on(const char *v) { return !strcmp(v, "1") || !strcmp(v, "ON") || !strcmp(v, "on"); }
static int hint_style(void) {
    int style = FLAG_GET(pad_style);
    return nintendo_layout && style == STYLE_XBOX ? STYLE_NINTENDO : style;
}

int bindings_pad_nintendo(void) { return FLAG_GET(pad_style) == STYLE_NINTENDO; }  /* which button confirms: by place */
int bindings_pad_style(void) { return hint_style(); }                    /* the controller drawn, its names */

/* YW4_HINTS: the device the button icons (and the overlay's views) follow for the whole run, for screenshots of
 * each style without a controller: 0 not set, 1 the keys, 2 + a style (Xbox, PlayStation, Nintendo). */
int bindings_hints_forced(void) {
    static int hint_env = -1;
    if (hint_env < 0) {
        const char *h = getenv("YW4_HINTS");
        hint_env = !h || !*h ? 0 : !strcmp(h, "key") ? 1 : !strcmp(h, "xbox") ? 2 : !strcmp(h, "ps") ? 3 : !strcmp(h, "nx") ? 4 : 0;
    }
    return hint_env;
}

/* The quick look's hold (window.c): what the game is to see of the pad's Back button (View / Create / Minus)
 * instead of the button itself: -1 the button, 0 not pressed, 1 pressed. */
static int back_shown = -1;
void bindings_pad_back(int state) { __atomic_store_n(&back_shown, state, __ATOMIC_RELEASE); }

/* The quick look's controller view (window.c): the whole pad is kept from the game while it shows, so a button
 * pressed to see it light up there does nothing in the game. */
static int pad_locked;
void bindings_pad_lock(int on) { __atomic_store_n(&pad_locked, on, __ATOMIC_RELEASE); }

/* A face button by name as the button it is on the connected controller; anything else as it is. */
static int resolve(int pad) {
    static const int nintendo[4] = {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH,
                                    SDL_GAMEPAD_BUTTON_WEST},
                     others[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                  SDL_GAMEPAD_BUTTON_NORTH};
    if (pad < PAD_FACE || pad > PAD_FACE + 3) return pad;
    return (FLAG_GET(pad_style) == STYLE_NINTENDO ? nintendo : others)[pad - PAD_FACE];
}

static const char *pad_label(int pad) {
    pad = resolve(pad);
    static const struct {
        int pad;
        const char *name[3];  /* Xbox, PlayStation, Nintendo */
    } labels[] = {
        /* \x01..\x08: the panel font's arrows (up, down, left, right) and PlayStation shapes (hud.c) */
        {SDL_GAMEPAD_BUTTON_SOUTH, {"A", "\x08", "B"}}, {SDL_GAMEPAD_BUTTON_EAST, {"B", "\x06", "A"}},
        {SDL_GAMEPAD_BUTTON_WEST, {"X", "\x07", "Y"}}, {SDL_GAMEPAD_BUTTON_NORTH, {"Y", "\x05", "X"}},
        {SDL_GAMEPAD_BUTTON_DPAD_UP, {"D-PAD \x01", "D-PAD \x01", "D-PAD \x01"}},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN, {"D-PAD \x02", "D-PAD \x02", "D-PAD \x02"}},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT, {"D-PAD \x03", "D-PAD \x03", "D-PAD \x03"}},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, {"D-PAD \x04", "D-PAD \x04", "D-PAD \x04"}},
        {AXIS(SDL_GAMEPAD_AXIS_LEFTY, 0), {"L STICK \x01", "L STICK \x01", "L STICK \x01"}},
        {AXIS(SDL_GAMEPAD_AXIS_LEFTY, 1), {"L STICK \x02", "L STICK \x02", "L STICK \x02"}},
        {AXIS(SDL_GAMEPAD_AXIS_LEFTX, 0), {"L STICK \x03", "L STICK \x03", "L STICK \x03"}},
        {AXIS(SDL_GAMEPAD_AXIS_LEFTX, 1), {"L STICK \x04", "L STICK \x04", "L STICK \x04"}},
        {AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 0), {"R STICK \x01", "R STICK \x01", "R STICK \x01"}},
        {AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 1), {"R STICK \x02", "R STICK \x02", "R STICK \x02"}},
        {AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 0), {"R STICK \x03", "R STICK \x03", "R STICK \x03"}},
        {AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 1), {"R STICK \x04", "R STICK \x04", "R STICK \x04"}},
        {SDL_GAMEPAD_BUTTON_BACK, {"VIEW", "SHARE", "MINUS"}}, {SDL_GAMEPAD_BUTTON_START, {"MENU", "OPTIONS", "PLUS"}},
        {SDL_GAMEPAD_BUTTON_GUIDE, {"GUIDE", "PS", "HOME"}},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, {"LB", "L1", "L"}}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, {"RB", "R1", "R"}},
        {AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1), {"LT", "L2", "ZL"}},
        {AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1), {"RT", "R2", "ZR"}},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK, {"L STICK PRESS", "L3", "L STICK PRESS"}},
        {SDL_GAMEPAD_BUTTON_RIGHT_STICK, {"R STICK PRESS", "R3", "R STICK PRESS"}},
    };
    for (size_t i = 0; i < sizeof labels / sizeof *labels; i++)
        if (labels[i].pad == pad) return labels[i].name[hint_style()];
    return pad_name(pad);  /* the D-pad, the sticks' directions: the same on every controller */
}

static int pad_from_name(const char *name) {
    for (size_t i = 0; i < sizeof pad_names / sizeof *pad_names; i++)
        if (!strcmp(pad_names[i].name, name)) return pad_names[i].pad;
    return PAD_NONE;
}

/* The Soultimate's controller binding, one button or a combo: in the settings file "L SHOULDER + R SHOULDER", on the
 * page by the controller's own names, the stick presses and the D-pad (its arrow alone) short, so three fit. */
static void combo_name(int pad, int shown, char *s, size_t n) {
    size_t o = (size_t)snprintf(s, n, "%s", pad == PAD_NONE ? "-" : "");
    for (int i = 0; i < COMBO_PARTS && o < n; i++) {
        const int p = combo_part(pad, i);
        if (p == PAD_NONE) break;
        const char *name = shown ? pad_label(p) : pad_name(p);
        if (shown && pad >= COMBO) {
            if (p == SDL_GAMEPAD_BUTTON_LEFT_STICK) name = "L3";
            else if (p == SDL_GAMEPAD_BUTTON_RIGHT_STICK) name = "R3";
            else if (p >= SDL_GAMEPAD_BUTTON_DPAD_UP && p <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) name += strlen("D-PAD ");
        }
        o += (size_t)snprintf(s + o, n - o, "%s%s", i ? " + " : "", name);
    }
}
static int combo_from_name(const char *name) {
    int parts[COMBO_PARTS], n = 0;
    while (n < COMBO_PARTS) {
        char one[32];
        const char *end = strstr(name, " + ");
        snprintf(one, sizeof one, "%.*s", (int)(end ? (size_t)(end - name) : strlen(name)), name);
        const int p = pad_from_name(one);
        if (p == PAD_NONE || (!combo_takes(resolve(p)) && (n || end))) return PAD_NONE;
        parts[n++] = p;
        if (!end) break;
        name = end + 3;
    }
    return combo_of(parts, n);
}

static const char *key_name(int scancode) {
    switch (scancode) {
    case MOUSE_BIND_LEFT: return "MOUSE LEFT";
    case MOUSE_BIND_RIGHT: return "MOUSE RIGHT";
    case MOUSE_BIND_MIDDLE: return "MOUSE MID";
    case MOUSE_BIND_X1: return "MOUSE 4";
    case MOUSE_BIND_X2: return "MOUSE 5";
    case MOUSE_BIND_WHEEL_UP: return "WHEEL UP";
    case MOUSE_BIND_WHEEL_DOWN: return "WHEEL DOWN";
    default: {
        const char *n = scancode ? SDL_GetScancodeName((SDL_Scancode)scancode) : "";
        return n && *n ? n : "-";
    }
    }
}

/* On the Controls page: the minus key by name, as "-" there is an empty slot */
static const char *key_shown(int sc) { return sc == SDL_SCANCODE_MINUS ? "MINUS" : key_name(sc); }

static const char *key_save_name(int sc) {
    switch (sc) {
    case MOUSE_BIND_LEFT: return "MOUSE_LEFT";
    case MOUSE_BIND_RIGHT: return "MOUSE_RIGHT";
    case MOUSE_BIND_MIDDLE: return "MOUSE_MID";
    case MOUSE_BIND_X1: return "MOUSE_4";
    case MOUSE_BIND_X2: return "MOUSE_5";
    case MOUSE_BIND_WHEEL_UP: return "WHEEL_UP";
    case MOUSE_BIND_WHEEL_DOWN: return "WHEEL_DOWN";
    default: {
        /* a key without a name, one whose name is another key's, and the minus key, whose name is the "-" that stands for no
         * key here: by number, or the binding was gone at the next start */
        static char number[24];  /* settings_save writes one file at a time */
        const char *n = key_name(sc);
        if (!sc || (strcmp(n, "-") && SDL_GetScancodeFromName(n) == (SDL_Scancode)sc)) return n;
        snprintf(number, sizeof number, "SCANCODE_%d", sc);
        return number;
    }
    }
}

static int key_from_name(const char *name) {
    if (!strcmp(name, "-")) return 0;
    if (!strcmp(name, "MOUSE_LEFT") || !strcmp(name, "MOUSE LEFT")) return MOUSE_BIND_LEFT;
    if (!strcmp(name, "MOUSE_RIGHT") || !strcmp(name, "MOUSE RIGHT")) return MOUSE_BIND_RIGHT;
    if (!strcmp(name, "MOUSE_MID") || !strcmp(name, "MOUSE MIDDLE") || !strcmp(name, "MOUSE_MIDDLE")) return MOUSE_BIND_MIDDLE;
    if (!strcmp(name, "MOUSE_4") || !strcmp(name, "MOUSE 4")) return MOUSE_BIND_X1;
    if (!strcmp(name, "MOUSE_5") || !strcmp(name, "MOUSE 5")) return MOUSE_BIND_X2;
    if (!strcmp(name, "WHEEL_UP") || !strcmp(name, "WHEEL UP")) return MOUSE_BIND_WHEEL_UP;
    if (!strcmp(name, "WHEEL_DOWN") || !strcmp(name, "WHEEL DOWN")) return MOUSE_BIND_WHEEL_DOWN;
    int sc = 0;
    if (sscanf(name, "SCANCODE_%d", &sc) == 1) return sc > 0 && sc < SDL_SCANCODE_COUNT ? sc : 0;
    return (int)SDL_GetScancodeFromName(name);
}

/* ---- reading the controls */

/* How far a gamepad input is pressed, 0..32767. */
static int32_t pad_amount(SDL_Gamepad *g, int pad) {
    pad = resolve(pad);
    if (!g || pad == PAD_NONE) return 0;
    if (__atomic_load_n(&pad_locked, __ATOMIC_ACQUIRE)) return 0;
    if (pad == SDL_GAMEPAD_BUTTON_BACK) {  /* held back while the window waits to see a press or a hold */
        int shown = __atomic_load_n(&back_shown, __ATOMIC_ACQUIRE);
        if (shown >= 0) return shown ? 32767 : 0;
    }
    if (pad < PAD_AXIS) return SDL_GetGamepadButton(g, (SDL_GamepadButton)pad) ? 32767 : 0;
    int32_t v = SDL_GetGamepadAxis(g, (SDL_GamepadAxis)((pad - PAD_AXIS) / 2));
    if (!((pad - PAD_AXIS) & 1)) v = -v;
    return v < 0 ? 0 : v > 32767 ? 32767 : v;
}

/* Our inputs (Run (hold), Run / Walk), as of the window's last poll (run.c reads them on the game's thread). */
static int run_held;
int bindings_run_held(void) { return __atomic_load_n(&run_held, __ATOMIC_ACQUIRE); }

/* The Soultimate's button (IN_SOUL). The game does the Soultimate when X and A are down together in a fight, so in a
 * fight this presses both. Its buttons are the game's too (L, R...): from the moment they are all down until each is
 * let go, they press nothing else. Before that a button does its own job as always: waiting to see whether the others
 * follow would delay it in every fight. */
static int soul_hidden[COMBO_PARTS] = {PAD_NONE, PAD_NONE, PAD_NONE}, soul_hiding;  /* bindings_read's thread only */
static int pad_down(SDL_Gamepad *g, int pad) { return pad_amount(g, pad) > (pad >= PAD_AXIS ? 16000 : 0); }

/* The fight itself: not the start choice, the Stopwatching menu, Blasters' chat, the events and the results, where A
 * confirms. Blasters' missions have no stages (battle.h): there, not with the R menu open, whose A can retire. */
static int in_fight(int battle) {
    if (!battle || mousemenu_stopwatch() || mousemenu_dpad_menu()) return 0;
    return battle_busters() ? !mousemenu_open() : battle_stage() == BATTLE_MAIN;
}

static int soul_read(SDL_Gamepad *g, int pad, int battle) {
    int down = battle && pad != PAD_NONE;
    for (int i = 0; down && i < COMBO_PARTS; i++) {
        const int p = combo_part(pad, i);
        if (p != PAD_NONE && !pad_down(g, p)) down = 0;
    }
    down = down && in_fight(battle);  /* asked last: every reading of a battle comes here */
    if (!down && !soul_hiding) return 0;
    soul_hiding = 0;
    for (int i = 0; i < COMBO_PARTS; i++) {
        if (down) soul_hidden[i] = resolve(combo_part(pad, i));
        else if (soul_hidden[i] != PAD_NONE && !pad_down(g, soul_hidden[i])) soul_hidden[i] = PAD_NONE;
        soul_hiding |= soul_hidden[i] != PAD_NONE;
    }
    return down;
}

static int soul_hides(int pad) {
    pad = resolve(pad);
    for (int i = 0; i < COMBO_PARTS; i++)
        if (pad != PAD_NONE && soul_hidden[i] == pad) return 1;
    return 0;
}

static int battle_key_used(const Bound *battle_set, int key) {  /* the key does something in the battle set */
    for (int j = 0; key && j < NINPUTS; j++)
        for (int m = 0; m < BIND_KEYS; m++)
            if (battle_set[j].keys[m] == key) return 1;
    return 0;
}

/* The keys in use now: the field set, or the battle set in battles (not under Blasters' chat: mousemenu_dpad_menu). In
 * Blasters' missions (battle_busters) a button with no battle key takes the field set's, unless that key does
 * something else in battle (owner, 2026-11-20: the mission map's bell showed N/A: L has no battle key; the field set's
 * is the owner's 1). L still without one there (the field's 1 is the D-pad's left in battle) takes 2: the bell, in
 * missions only (owner, 2026-11-20: "make it a blaster specific"). Its own copy per thread, taken under sets_lock so
 * a rebind is whole: the input's and the hint icons' threads both ask. */
static const Bound *keys_now(int battle) {
    static _Thread_local Bound mix[NINPUTS];
    const int field = !battle || mousemenu_dpad_menu(), busters = !field && battle_busters();
    Bound fset[NINPUTS], bset[NINPUTS];  /* the sets at one moment (the other modules were asked above) */
    host_lock(&sets_lock);
    memcpy(mix, sets[field ? SET_FIELD : SET_BATTLE], sizeof mix);
    if (busters) memcpy(bset, mix, sizeof bset), memcpy(fset, sets[SET_FIELD], sizeof fset);
    host_unlock(&sets_lock);
    if (!busters) return mix;
    static int in_l = -2;
    if (in_l == -2) in_l = input_by_id("L");
    for (int i = 0; i < NINPUTS; i++) {
        if (inputs[i].bit < 0) continue;  /* the sticks and our own (Run) keep the battle's */
        int none = 1;
        for (int k = 0; k < BIND_KEYS; k++) none &= mix[i].keys[k] == 0;
        if (!none) continue;
        int any = 0;
        for (int k = 0; k < BIND_KEYS; k++) {
            int key = fset[i].keys[k];
            mix[i].keys[k] = battle_key_used(bset, key) ? 0 : key;
            any |= mix[i].keys[k] != 0;
        }
        if (!any && i == in_l && !battle_key_used(bset, SDL_SCANCODE_2)) mix[i].keys[0] = SDL_SCANCODE_2;
    }
    return mix;
}

void bindings_read(const bool *keyboard, uint32_t mouse_buttons, int wheel_up, int wheel_down,
                   struct SDL_Gamepad *gamepad, uint64_t *buttons, int32_t sticks[4]) {
    sets_ready();
    int battle = battle_active();
    /* Blasters' chat in a mission (mousemenu_dpad_menu): the field set's keys, a menu's (owner, 2026-11-20:
     * the chat's tabs are L / R, the field set's 1 / 3; the battle set has no L and its R is A's E). The mouse keeps
     * the battle's. */
    const Bound *use = keys_now(battle);
    static int layout_env_read;
    if (!layout_env_read) {  /* YW4_NINTENDO_LAYOUT from the environment, with or without a settings file line */
        const char *e = getenv("YW4_NINTENDO_LAYOUT");
        if (e && *e) nintendo_layout = !strcmp(e, "1") || !strcmp(e, "ON") || !strcmp(e, "on");
        layout_env_read = 1;
    }
    static int model_env = -1;  /* YW4_PS_MODEL=3/4/5: that PlayStation model's names, for tests without the pad */
    if (model_env < 0) {
        const char *e = getenv("YW4_PS_MODEL");
        model_env = e && (atoi(e) == 3 || atoi(e) == 4 || atoi(e) == 5) ? atoi(e) : 0;
        if (model_env) FLAG_SET(ps_model, model_env);
    }
    static int x360_env = -1;  /* YW4_XBOX360=1 (0): an Xbox 360 pad's names (or not), for tests without the pad */
    if (x360_env < 0) {
        const char *e = getenv("YW4_XBOX360");
        x360_env = e && *e ? 1 : 0;
        if (x360_env) FLAG_SET(xbox360, atoi(e) != 0);
    }
    if (gamepad) {
        SDL_GamepadType t = SDL_GetGamepadType(gamepad);
        if (!model_env && (t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5))
            FLAG_SET(ps_model, t == SDL_GAMEPAD_TYPE_PS3 ? 3 : t == SDL_GAMEPAD_TYPE_PS4 ? 4 : 5);
        /* an Xbox-style pad: a 360 one (or one that says it is: many third-party pads) has Back and Start */
        if (!x360_env && t != SDL_GAMEPAD_TYPE_PS3 && t != SDL_GAMEPAD_TYPE_PS4 && t != SDL_GAMEPAD_TYPE_PS5 &&
            !(t >= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO && t <= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR))
            FLAG_SET(xbox360, t == SDL_GAMEPAD_TYPE_XBOX360);
        FLAG_SET(pad_style, t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5
                                ? STYLE_PLAYSTATION
                            : t >= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO && t <= SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR
                                ? STYLE_NINTENDO
                                : STYLE_XBOX);
        if (!had_pad) FLAG_SET(using_pad, 1), had_pad = 1;
    } else {
        FLAG_SET(using_pad, 0), had_pad = 0;
    }
    uint64_t kb = 0, pb = 0;  /* the Switch buttons the keys and the mouse press, and the controller */
    int32_t key_stick[4] = {0, 0, 0, 0}, pad_stick[4] = {0, 0, 0, 0};
    const int soul_pad = soul_read(gamepad, use[IN_SOUL].pad, battle);
    int any_key = 0, any_pad = soul_pad, soul_key = 0;
    /* the mouse's parts held now, and the Switch input each presses in this set (mouse_map) */
    const int held[BMOUSE_PARTS] = {(mouse_buttons & SDL_BUTTON_LMASK) != 0, (mouse_buttons & SDL_BUTTON_RMASK) != 0,
                                    (mouse_buttons & SDL_BUTTON_MMASK) != 0, wheel_up != 0, wheel_down != 0};
    int mouse_now[BMOUSE_PARTS];  /* a copy: a rebind on the window's thread is whole to us */
    host_lock(&sets_lock);
    memcpy(mouse_now, mouse_map[battle ? SET_BATTLE : SET_FIELD], sizeof mouse_now);
    host_unlock(&sets_lock);
    const int *mouse = mouse_now;
    /* the title screen's menus (pause.c scene_on_title) and conversations outside battles (mousemenu.c
     * mousemenu_talking): the mouse as a menu's, whatever the sets say (owner, 2026-11-15): left A (confirm), right
     * B (back, cancel), the wheel D-pad up and down (between choices); the wheel press nothing */
    static int title_mouse[BMOUSE_PARTS] = {-2}, sideways_mouse[BMOUSE_PARTS], map_mouse[BMOUSE_PARTS];
    if (title_mouse[0] == -2) {
        static const char *const ids[BMOUSE_PARTS] = {"A", "B", NULL, "DPAD_UP", "DPAD_DOWN"};
        static const char *const side[BMOUSE_PARTS] = {"A", "B", NULL, "DPAD_LEFT", "DPAD_RIGHT"};
        static const char *const map[BMOUSE_PARTS] = {"A", "B", NULL, "RS_UP", "RS_DOWN"};  /* the map zooms on RS */
        for (int p = 0; p < BMOUSE_PARTS; p++) {
            title_mouse[p] = ids[p] ? input_by_id(ids[p]) : -1;
            sideways_mouse[p] = side[p] ? input_by_id(side[p]) : -1;
            map_mouse[p] = map[p] ? input_by_id(map[p]) : -1;
        }
    }
    /* a Yes / No box with its buttons side by side (mousemenu_sideways): the wheel steps left (up) and right (down) */
    if (scene_on_title() || (mousemenu_talking() && !battle)) mouse = mousemenu_sideways() ? sideways_mouse : title_mouse;
    /* the Diary with its 5 slots (savefs_diary_open; title > Continue, and Save in the game): the wheel steps the
     * slot, as Left / Right do (savefs.c; owner, 2026-11-17); the clicks confirm and go back */
    /* stacked rows (title > Continue, savefs_diary_rows): the wheel moves up and down them, and left and right on their
     * Yes / No box */
    if (savefs_diary_open()) mouse = savefs_diary_rows() && !mousemenu_sideways() ? title_mouse : sideways_mouse;
    /* the map (mousemenu_map): the wheel zooms (the right stick up and down); its moving pans (window.c). Mirapo's
     * list over it (mousemenu_mirapo): a menu's mouse, the wheel up and down its rows (owner, 2026-11-18) */
    /* (its Map Pin row, mousemenu_map_pin: the wheel steps the pins left and right, the clicks place and go back) */
    if (mousemenu_map() && !battle)
        mouse = mousemenu_mirapo() ? title_mouse : mousemenu_map_pin() ? sideways_mouse : map_mouse;
    /* Naviwoof Guide's row of pins (mousemenu_naviwoof): the wheel steps left and right, left click confirms (Start
     * guiding), right click goes back (owner, 2026-11-16) */
    if (mousemenu_naviwoof() && !battle) mouse = sideways_mouse;
    /* the battle's Stopwatching menu and its pages (mousemenu_stopwatch): the clicks confirm (A) and go back (B); the
     * wheel and its press keep the battle set's (the wheel's D-pad already moves the menu) */
    static int stopwatch_mouse[BMOUSE_PARTS];
    if (battle && mousemenu_stopwatch()) {
        memcpy(stopwatch_mouse, mouse, sizeof stopwatch_mouse);
        stopwatch_mouse[BMOUSE_LEFT] = input_by_id("A"), stopwatch_mouse[BMOUSE_RIGHT] = input_by_id("B");
        mouse = stopwatch_mouse;
    } else if (mousemenu_stopwatch() && mouse != map_mouse) {
        /* before the fight's frames run (the battle's start choice, Start Battle / Stopwatching), and Yes / No boxes:
         * a menu's mouse, the wheel as the D-pad (left and right on a Yes / No box) */
        mouse = mousemenu_sideways() ? sideways_mouse : title_mouse;
    }
    /* the battle's Stopwatching menu switches the ally with L, the fight with the left stick press (the owner's Tab;
     * owner, 2026-11-15: "I really don't know why they did it this way"): there, the left stick press's keys press
     * L too, so the same key switches the ally in both */
    static int in_l = -2, in_ls;
    if (in_l == -2) in_l = input_by_id("L"), in_ls = input_by_id("LS_PRESS");
    const int ally_too = battle && mousemenu_stopwatch() && in_l >= 0 && in_ls >= 0;
    for (int i = 0; i < NINPUTS; i++) {
        int key = 0;
        for (int k = 0; k < BIND_KEYS; k++) {
            int sc = use[i].keys[k];
            if (sc && keyboard && sc < SDL_SCANCODE_COUNT) key |= keyboard[sc];
            if (ally_too && i == in_l) {
                int ls = use[in_ls].keys[k];
                if (ls && keyboard && ls < SDL_SCANCODE_COUNT) key |= keyboard[ls];
            }
        }
        for (int p = 0; p < BMOUSE_PARTS; p++)
            if (mouse[p] == i && held[p]) key = 1;
        any_key |= key;
        if (i == IN_SOUL) {  /* its controller buttons: soul_read, above */
            soul_key = key;
            continue;
        }
        int32_t amount = soul_hiding && soul_hides(use[i].pad) ? 0 : pad_amount(gamepad, use[i].pad);
        if (inputs[i].bit == INPUT_OURS) {  /* Run (hold), Run / Walk: kept for run.c, never sent to the game */
            int pressed = amount > (use[i].pad >= PAD_AXIS ? 16000 : 0);
            any_pad |= pressed;
            __atomic_store_n(&run_held, key || pressed, __ATOMIC_RELEASE);
            continue;
        }
        if (inputs[i].bit >= 0) {
            /* a stick or trigger counts as a button pushed past half way */
            int pressed = amount > (use[i].pad >= PAD_AXIS ? 16000 : 0);
            any_pad |= pressed;
            if (key) kb |= 1ull << inputs[i].bit;
            if (pressed) pb |= 1ull << inputs[i].bit;
        } else {
            key_stick[inputs[i].stick] += inputs[i].sign * (key ? 32767 : 0);
            pad_stick[inputs[i].stick] += inputs[i].sign * amount;
        }
    }
    /* a Soultimate button of the player's own takes the place of X + A, on the device it is on: there A isn't sent while
     * X is held. A without X still is, as always */
    const uint64_t a = 1ull << inputs[IN_A].bit, xa = a | 1ull << inputs[IN_X].bit;
    int own_key = 0;
    for (int k = 0; k < BIND_KEYS && (kb & xa) == xa; k++) own_key |= use[IN_SOUL].keys[k] != 0;
    for (int p = 0; p < BMOUSE_PARTS && (kb & xa) == xa; p++) own_key |= mouse[p] == IN_SOUL;
    const int own_pad = (pb & xa) == xa && use[IN_SOUL].pad != PAD_NONE;
    if (soul_pad || ((soul_key || own_key || own_pad) && in_fight(battle))) {
        if (own_key) kb &= ~a;
        if (own_pad) pb &= ~a;
        if (soul_key || soul_pad) kb |= xa;
    }
    uint64_t b = kb | pb;
    for (int i = 0; i < 4; i++) {
        int32_t v = pad_stick[i] > 32767 ? 32767 : pad_stick[i] < -32767 ? -32767 : pad_stick[i];
        int32_t k = key_stick[i] > 32767 ? 32767 : key_stick[i] < -32767 ? -32767 : key_stick[i];
        if (v > 4000 || v < -4000) any_pad = 1;
        sticks[i] = v > 4000 || v < -4000 ? v : k;  /* dead zone: the keyboard wins near the centre */
    }
    /* Blasters' chat moves on the D-pad only (mousemenu_dpad_menu): the keyboard's left stick keys press it
     * there (owner, 2026-11-20: W / S didn't move them). A pad has its own D-pad. */
    if (mousemenu_dpad_menu()) {
        static int du = -2, dd, dl, dr;
        if (du == -2) du = input_by_id("DPAD_UP"), dd = input_by_id("DPAD_DOWN"), dl = input_by_id("DPAD_LEFT"),
                      dr = input_by_id("DPAD_RIGHT");
        const int lx = key_stick[0], ly = key_stick[1];  /* left stick: x (+ right), y (+ up) */
        const int dirs[4][2] = {{du, ly > 0}, {dd, ly < 0}, {dl, lx < 0}, {dr, lx > 0}};
        for (int d = 0; d < 4; d++)
            if (dirs[d][1] && dirs[d][0] >= 0 && inputs[dirs[d][0]].bit >= 0) b |= 1ull << inputs[dirs[d][0]].bit;
        /* and only the D-pad: the keys' stick would walk the player in the mission behind the chat (owner,
         * 2026-11-20). A pad's own stick stays the game's to handle. */
        for (int i = 0; i < 2; i++)
            if (!(pad_stick[i] > 4000 || pad_stick[i] < -4000)) sticks[i] = 0;
    }
    if (any_pad) FLAG_SET(using_pad, 1);
    else if (any_key) FLAG_SET(using_pad, 0);
    int hint_env = bindings_hints_forced();
    if (hint_env == 1) FLAG_SET(using_pad, 0);
    else if (hint_env >= 2) FLAG_SET(using_pad, 1), FLAG_SET(pad_style, hint_env - 2);
    /* Blasters' R menu, Field Camera highlighted: it changes on Left / Right only and A does nothing, so A (the
     * owner's E, or a pad's A) steps it right, cycling (owner, 2026-11-20) */
    if (mousemenu_r_menu_camera_row()) {
        static int in_a = -2, in_right;
        if (in_a == -2) in_a = input_by_id("A"), in_right = input_by_id("DPAD_RIGHT");
        if (in_a >= 0 && in_right >= 0 && inputs[in_a].bit >= 0 && inputs[in_right].bit >= 0 &&
            (b >> inputs[in_a].bit & 1))
            b = (b & ~(1ull << inputs[in_a].bit)) | 1ull << inputs[in_right].bit;
    }
    *buttons = b;
}

/* ---- the mouse turns the camera (hook inside f_846260 at main+0x846bac, overrides.toml)
 *
 * f_846260 (x22: the field camera's pad state) still has the PC build's mouse path: at 0x846bac it reads a
 * mouse movement (floats at +0xcc, +0xd0); if that is nonzero and camera input is allowed (bytes +0x4ba and
 * +0x4bb both 0), it turns the camera by it, scaled by the game's own mouse camera speed (main+0x56b9130),
 * instead of by the right stick (+0xc0). The Switch build never writes +0xcc/+0xd0, so they stay 0 and only
 * the stick path runs. The hook writes the window's mouse movement since the last frame there, every time:
 * nothing else clears it. While the game locks the camera (+0x4ba or +0x4bb set) the movement is dropped. */

int yw4_hook_mouse_look(CPUState *ctx) {
    uint64_t cam = ctx->x[22];
    float dx, dy;
    window_mouse_motion(&dx, &dy);
    if (!cam) return 0;
    if (ld8(cam + 0x4ba) | ld8(cam + 0x4bb)) dx = dy = 0.0f;
    st32(cam + 0xcc, bits_f32(dx * mouse_sens(0)));
    st32(cam + 0xd0, bits_f32(-dy * mouse_sens(1)));  /* the window's y grows downwards */
    if (dx != 0.0f || dy != 0.0f) {
        st8(cam + 0x48a, 1);  /* what the game sets when the right stick moves the camera */
        st8(cam + 0x48b, 1);
        FLAG_SET(using_pad, 0);
    }
    return 0;
}

/* ---- on-screen button hints (hook on f_a8c3f0, main+0xa8c3f0; decision 0042)
 *
 * Button pictures in text are font icons ("gaiji"), named in the text as Switch tags such as
 * [$gaiji_bt02_s000]. The game loads five icon sheets (romfs data/nx/font/font.cpk) into a list at
 * [main+0x58654f8] (count at main+0x5865500):
 *   0: gaiji_ps4.g4tx     PlayStation         (gaiji_bt01..bt12, gaiji_key_*, gaiji_l*, gaiji_r*)
 *   1: gaiji_xinput.g4tx  Xbox                (the same 25 names)
 *   2: gaiji_key.g4tx     keyboard and mouse  (gaiji_a.., gaiji_space, gaiji_mouse_l, ...)
 *   3: gaiji_yw4.g4tx     the game's own icons
 *   4: gaiji_nx.g4tx      Switch              (gaiji_bt01_s000, ..., gaiji_lst_s100, ...)
 * f_a8c3f0 (x0 a sheet, x2 the requests, w3 their count) draws the requests it finds in that sheet, if the
 * sheet's byte +0x1c is set; a request is 0x38 bytes with the CRC-32 of its icon name at +0. It runs for each
 * sheet in turn, so before it runs for sheet 0 we switch sheets 0..2 on or off and swap each Switch button's
 * name for the icon of what is bound to that button now: a key, or the button on the connected controller.
 * Text already on screen follows on the next frame.
 *
 * btNN numbering: the game's own table of button icons (menu_nx_gaiji_config.cfg.bin) lists them in Sony's
 * pad bit order (select, L3, R3, start, up, right, down, left, L2, R2, L1, R1, triangle, circle, cross,
 * square), and every sheet uses the same numbers: bt01 is the top face button, bt02 the right one (Switch A),
 * bt03 the bottom one (Switch B), bt04 the left one. */

static uint32_t gaiji_crc(const char *s) {
    uint32_t c = ~0u;
    for (; *s; s++) c = crc32_update(c, (uint8_t)*s, 1, 0xedb88320u);
    return ~c;
}

#define WHEEL_ICON "gaiji_mouse_scr"  /* the same sheet's wheel, both ways */

/* The icon in gaiji_key.g4tx for a key or mouse binding, or NULL. */
static const char *key_gaiji(int sc) {
    switch (sc) {
    case MOUSE_BIND_LEFT: return "gaiji_mouse_l";
    case MOUSE_BIND_RIGHT: return "gaiji_mouse_r";
    case MOUSE_BIND_MIDDLE: return "gaiji_mouse_c";
    case MOUSE_BIND_X1: return "gaiji_mouse_4";
    case MOUSE_BIND_X2: return "gaiji_mouse_5";
    case MOUSE_BIND_WHEEL_UP: return "gaiji_mouse_scr_up";
    case MOUSE_BIND_WHEEL_DOWN: return "gaiji_mouse_scr_dwn";
    }

    static const char *const letters[26] = {
        "gaiji_a", "gaiji_b", "gaiji_c", "gaiji_d", "gaiji_e", "gaiji_f", "gaiji_g", "gaiji_h", "gaiji_i",
        "gaiji_j", "gaiji_k", "gaiji_l_key", "gaiji_m", "gaiji_n", "gaiji_o", "gaiji_p", "gaiji_q", "gaiji_r_key",
        "gaiji_s", "gaiji_t", "gaiji_u", "gaiji_v", "gaiji_w", "gaiji_x", "gaiji_y", "gaiji_z",
    };
    static const char *const digits[10] = {
        "gaiji_1", "gaiji_2", "gaiji_3", "gaiji_4", "gaiji_5",
        "gaiji_6", "gaiji_7", "gaiji_8", "gaiji_9", "gaiji_0",
    };
    static const char *const fn_keys[12] = {
        "gaiji_f1", "gaiji_f2", "gaiji_f3", "gaiji_f4", "gaiji_f5", "gaiji_f6",
        "gaiji_f7", "gaiji_f8", "gaiji_f9", "gaiji_f10", "gaiji_f11", "gaiji_f12",
    };
    static const char *const numpad[10] = {
        "gaiji_num0", "gaiji_num1", "gaiji_num2", "gaiji_num3", "gaiji_num4",
        "gaiji_num5", "gaiji_num6", "gaiji_num7", "gaiji_num8", "gaiji_num9",
    };

    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return letters[sc - SDL_SCANCODE_A];
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return digits[sc - SDL_SCANCODE_1];
    if (sc == SDL_SCANCODE_0) return digits[9];
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return fn_keys[sc - SDL_SCANCODE_F1];
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return numpad[sc - SDL_SCANCODE_KP_1 + 1];
    if (sc == SDL_SCANCODE_KP_0) return numpad[0];

    switch (sc) {
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return "gaiji_enter";
    case SDL_SCANCODE_ESCAPE: return "gaiji_esc";
    case SDL_SCANCODE_BACKSPACE: return "gaiji_backspace";
    case SDL_SCANCODE_TAB: return "gaiji_tab";
    case SDL_SCANCODE_SPACE: return "gaiji_space";
    case SDL_SCANCODE_CAPSLOCK: return "gaiji_capslock";
    case SDL_SCANCODE_LSHIFT: return "gaiji_shift_l";
    case SDL_SCANCODE_RSHIFT: return "gaiji_shift_r";
    case SDL_SCANCODE_LCTRL: return "gaiji_ctrl_l";
    case SDL_SCANCODE_RCTRL: return "gaiji_ctrl_r";
    case SDL_SCANCODE_LALT: return "gaiji_alt_l";
    case SDL_SCANCODE_RALT: return "gaiji_alt_r";
    case SDL_SCANCODE_UP: return "gaiji_up";
    case SDL_SCANCODE_DOWN: return "gaiji_down";
    case SDL_SCANCODE_LEFT: return "gaiji_left";
    case SDL_SCANCODE_RIGHT: return "gaiji_right";
    case SDL_SCANCODE_INSERT: return "gaiji_insert";
    case SDL_SCANCODE_DELETE: return "gaiji_delete";
    case SDL_SCANCODE_HOME: return "gaiji_home";
    case SDL_SCANCODE_END: return "gaiji_end";
    case SDL_SCANCODE_PAGEUP: return "gaiji_pageup";
    case SDL_SCANCODE_PAGEDOWN: return "gaiji_pagedown";
    case SDL_SCANCODE_PAUSE: return "gaiji_pause";
    case SDL_SCANCODE_SCROLLLOCK: return "gaiji_scrolllock";
    case SDL_SCANCODE_NUMLOCKCLEAR: return "gaiji_numlock";
    case SDL_SCANCODE_MINUS: return "gaiji_symbol00";
    case SDL_SCANCODE_EQUALS: return "gaiji_eu01";
    case SDL_SCANCODE_LEFTBRACKET: return "gaiji_symbol04";
    case SDL_SCANCODE_RIGHTBRACKET: return "gaiji_symbol07";
    case SDL_SCANCODE_BACKSLASH: return "gaiji_symbol11";
    case SDL_SCANCODE_SEMICOLON: return "gaiji_symbol05";
    case SDL_SCANCODE_APOSTROPHE: return "gaiji_eu02";
    case SDL_SCANCODE_GRAVE: return "gaiji_eu09";
    case SDL_SCANCODE_COMMA: return "gaiji_symbol08";
    case SDL_SCANCODE_PERIOD: return "gaiji_symbol09";
    case SDL_SCANCODE_SLASH: return "gaiji_symbol10";
    case SDL_SCANCODE_KP_DIVIDE: return "gaiji_num_symbol10";
    case SDL_SCANCODE_KP_MULTIPLY: return "gaiji_num_eu06";
    case SDL_SCANCODE_KP_MINUS: return "gaiji_num_symbol00";
    case SDL_SCANCODE_KP_PLUS: return "gaiji_num_eu10";
    case SDL_SCANCODE_KP_PERIOD: return "gaiji_num_symbol09";
    default: return NULL;
    }
}

/* The button icons. nx: the Switch name before its style suffix (_s000, _l001, ...); suffix: for the D-pad and
 * stick direction variants, their one style; pad: the PlayStation and Xbox name; row: the Switch input
 * (inputs[]) it stands for, -1 for a group (the whole D-pad, a stick). */
enum {
    G_SELECT, G_L3, G_R3, G_START, G_UP, G_RIGHT, G_DOWN, G_LEFT, G_L2, G_R2, G_L1, G_R1,
    G_NORTH, G_EAST, G_SOUTH, G_WEST, G_DPAD_LR, G_DPAD_UPDOWN, G_DPAD, G_LSTICK, G_RSTICK,
    G_LSTICK_LR, G_LSTICK_UPDOWN, G_RSTICK_LR, G_RSTICK_UPDOWN, NGLYPHS
};
static const struct {
    const char *nx, *suffix, *pad;
    int row;
} glyphs[NGLYPHS] = {
    [G_SELECT] = {"gaiji_bt09", NULL, "gaiji_bt09", IN_MINUS},
    [G_L3] = {"gaiji_bt11", NULL, "gaiji_bt11", IN_LS_PRESS},
    [G_R3] = {"gaiji_bt12", NULL, "gaiji_bt12", IN_RS_PRESS},
    [G_START] = {"gaiji_bt10", NULL, "gaiji_bt10", IN_PLUS},
    [G_UP] = {"gaiji_key_up", NULL, "gaiji_key_up", IN_DPAD_UP},
    [G_RIGHT] = {"gaiji_key_rt", NULL, "gaiji_key_rt", IN_DPAD_RIGHT},
    [G_DOWN] = {"gaiji_key_dwn", NULL, "gaiji_key_dwn", IN_DPAD_DOWN},
    [G_LEFT] = {"gaiji_key_lt", NULL, "gaiji_key_lt", IN_DPAD_LEFT},
    [G_L2] = {"gaiji_bt06", NULL, "gaiji_bt06", IN_ZL},
    [G_R2] = {"gaiji_bt08", NULL, "gaiji_bt08", IN_ZR},
    [G_L1] = {"gaiji_bt05", NULL, "gaiji_bt05", IN_L},
    [G_R1] = {"gaiji_bt07", NULL, "gaiji_bt07", IN_R},
    [G_NORTH] = {"gaiji_bt01", NULL, "gaiji_bt01", IN_X},
    [G_EAST] = {"gaiji_bt02", NULL, "gaiji_bt02", IN_A},
    [G_SOUTH] = {"gaiji_bt03", NULL, "gaiji_bt03", IN_B},
    [G_WEST] = {"gaiji_bt04", NULL, "gaiji_bt04", IN_Y},
    [G_DPAD_LR] = {"gaiji_key_all", "s100", "gaiji_key_lr", -1},
    [G_DPAD_UPDOWN] = {"gaiji_key_all", "s200", "gaiji_key_updwn", -1},
    [G_DPAD] = {"gaiji_key_all", NULL, "gaiji_key_all", -1},
    [G_LSTICK] = {"gaiji_lst", NULL, "gaiji_l", -1},
    [G_RSTICK] = {"gaiji_rst", NULL, "gaiji_r", -1},
    [G_LSTICK_LR] = {"gaiji_lst", "s100", "gaiji_l_lr", -1},
    [G_LSTICK_UPDOWN] = {"gaiji_lst", "s200", "gaiji_l_updwn", -1},
    [G_RSTICK_LR] = {"gaiji_rst", "s100", "gaiji_r_lr", -1},
    [G_RSTICK_UPDOWN] = {"gaiji_rst", "s200", "gaiji_r_updwn", -1},
};

/* The Switch sheet's style suffixes; not every icon has every style (nx_has). */
static const char *const nx_styles[] = {"s000", "s001", "s002", "s003", "s010", "s020", "l000", "l001", "m000"};
enum { NSTYLES = sizeof nx_styles / sizeof *nx_styles };

/* The icon for a controller button or stick, by its position (south: the bottom face button), or -1. */
static int glyph_for_pad(int pad) {
    switch (pad) {
    case SDL_GAMEPAD_BUTTON_NORTH: return G_NORTH;
    case SDL_GAMEPAD_BUTTON_EAST: return G_EAST;
    case SDL_GAMEPAD_BUTTON_SOUTH: return G_SOUTH;
    case SDL_GAMEPAD_BUTTON_WEST: return G_WEST;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return G_L1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return G_R1;
    case AXIS(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 1): return G_L2;
    case AXIS(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1): return G_R2;
    case SDL_GAMEPAD_BUTTON_BACK: return G_SELECT;
    case SDL_GAMEPAD_BUTTON_START: return G_START;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return G_L3;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return G_R3;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return G_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return G_RIGHT;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return G_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return G_LEFT;
    case AXIS(SDL_GAMEPAD_AXIS_LEFTX, 0): case AXIS(SDL_GAMEPAD_AXIS_LEFTX, 1): return G_LSTICK_LR;
    case AXIS(SDL_GAMEPAD_AXIS_LEFTY, 0): case AXIS(SDL_GAMEPAD_AXIS_LEFTY, 1): return G_LSTICK_UPDOWN;
    case AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 0): case AXIS(SDL_GAMEPAD_AXIS_RIGHTX, 1): return G_RSTICK_LR;
    case AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 0): case AXIS(SDL_GAMEPAD_AXIS_RIGHTY, 1): return G_RSTICK_UPDOWN;
    default: return -1;
    }
}

static void nx_name(int g, int style, char *out, size_t size) {
    snprintf(out, size, "%s_%s", glyphs[g].nx, glyphs[g].suffix ? glyphs[g].suffix : nx_styles[style]);
}

/* Every Switch icon name the game may ask for: its CRC, which icon, which style. */
static struct {
    uint32_t crc;
    uint8_t glyph, style;
} nx_names[NGLYPHS * NSTYLES];
static int n_nx_names;
static uint8_t nx_slot[512];  /* nx_names by their CRC's low bits: 1 + where it is, the next free slot when taken */
_Static_assert(NGLYPHS * NSTYLES < 255, "nx_slot holds 1 + an nx_names[] index");
static uint32_t pad_crc[NGLYPHS];

static void gaiji_init(void) {
    if (n_nx_names) return;
    for (int g = 0; g < NGLYPHS; g++) {
        pad_crc[g] = gaiji_crc(glyphs[g].pad);
        for (int s = 0; s < (glyphs[g].suffix ? 1 : NSTYLES); s++) {
            char name[48];
            nx_name(g, s, name, sizeof name);
            nx_names[n_nx_names].crc = gaiji_crc(name);
            nx_names[n_nx_names].glyph = (uint8_t)g;
            nx_names[n_nx_names].style = (uint8_t)s;
            unsigned at = nx_names[n_nx_names++].crc % 512;
            while (nx_slot[at]) at = (at + 1) % 512;
            nx_slot[at] = (uint8_t)n_nx_names;
        }
    }
}

/* The Switch sheet has this icon in this style (gaiji_nx.g4tx's names). */
static int nx_has(const char *name) {
    static const char *const sheet[] = {
        "gaiji_bt01_l000", "gaiji_bt01_l001", "gaiji_bt01_s000", "gaiji_bt01_s001", "gaiji_bt01_s002",
        "gaiji_bt01_s010", "gaiji_bt02_l000", "gaiji_bt02_l001", "gaiji_bt02_s000", "gaiji_bt02_s001",
        "gaiji_bt02_s002", "gaiji_bt02_s003", "gaiji_bt02_s010", "gaiji_bt03_l000", "gaiji_bt03_l001",
        "gaiji_bt03_s000", "gaiji_bt03_s001", "gaiji_bt03_s002", "gaiji_bt03_s010", "gaiji_bt03_s020",
        "gaiji_bt04_l000", "gaiji_bt04_l001", "gaiji_bt04_s000", "gaiji_bt04_s001", "gaiji_bt04_s002",
        "gaiji_bt04_s003", "gaiji_bt04_s010", "gaiji_bt05_s000", "gaiji_bt05_s001", "gaiji_bt05_s002",
        "gaiji_bt05_s010", "gaiji_bt06_s000", "gaiji_bt06_s001", "gaiji_bt06_s002", "gaiji_bt06_s010",
        "gaiji_bt06_s020", "gaiji_bt07_s000", "gaiji_bt07_s001", "gaiji_bt07_s002", "gaiji_bt07_s010",
        "gaiji_bt08_s000", "gaiji_bt08_s001", "gaiji_bt08_s002", "gaiji_bt08_s010", "gaiji_bt08_s020",
        "gaiji_bt09_s000", "gaiji_bt09_s001", "gaiji_bt09_s002", "gaiji_bt09_s010", "gaiji_bt10_s000",
        "gaiji_bt10_s001", "gaiji_bt10_s002", "gaiji_bt10_s010", "gaiji_bt10_s020", "gaiji_bt11_s000",
        "gaiji_bt11_s001", "gaiji_bt11_s002", "gaiji_bt11_s010", "gaiji_bt12_s000", "gaiji_bt12_s001",
        "gaiji_bt12_s002", "gaiji_bt12_s010", "gaiji_key_all_m000", "gaiji_key_all_s000", "gaiji_key_all_s002",
        "gaiji_key_all_s010", "gaiji_key_all_s100", "gaiji_key_all_s200", "gaiji_key_dwn_s000",
        "gaiji_key_dwn_s001", "gaiji_key_dwn_s002", "gaiji_key_lt_s000", "gaiji_key_lt_s001", "gaiji_key_lt_s002",
        "gaiji_key_rt_s000", "gaiji_key_rt_s001", "gaiji_key_rt_s002", "gaiji_key_up_s000", "gaiji_key_up_s001",
        "gaiji_key_up_s002", "gaiji_lst_s000", "gaiji_lst_s001", "gaiji_lst_s002", "gaiji_lst_s010",
        "gaiji_lst_s100", "gaiji_lst_s200", "gaiji_rst_s000", "gaiji_rst_s001", "gaiji_rst_s002",
        "gaiji_rst_s010", "gaiji_rst_s100", "gaiji_rst_s200",
    };
    for (size_t i = 0; i < sizeof sheet / sizeof *sheet; i++)
        if (!strcmp(sheet[i], name)) return 1;
    return 0;
}

enum { SHEET_NX, SHEET_KEY, SHEET_PAD };

/* "N/A" for a button with nothing bound (owner, 2026-11-15): one icon per style, our drawings (gaiji_create.h),
 * written over keyboard-sheet cells the hints never show (bindings_patch_sheet); that sheet is always on. */
static int na_written;
static int na_ready(void) { return __atomic_load_n(&na_written, __ATOMIC_ACQUIRE); }
static uint32_t na_crc(int i) {
    static uint32_t crcs[GAIJI_NAS];
    if (!crcs[i]) crcs[i] = gaiji_crc(gaiji_na_at[i].name);
    return crcs[i];
}
static int na_style(uint32_t crc) {  /* which N/A icon a name is, or -1 */
    if (!na_ready()) return -1;
    for (int i = 0; i < GAIJI_NAS; i++)
        if (na_crc(i) == crc) return i;
    return -1;
}

static int nx_find(uint32_t crc) {  /* the Switch icon name with this CRC (nx_names), or -1: one of the game's own icons */
    for (unsigned at = crc % 512; nx_slot[at]; at = (at + 1) % 512)
        if (nx_names[nx_slot[at] - 1].crc == crc) return nx_slot[at] - 1;
    return -1;
}

/* A controller button's icon in the hints' style, where the game asked for the Switch's glyph g; 0: that one is it. */
static uint32_t pad_icon(int shown, int g, int style, int *sheet) {
    if (hint_style() != STYLE_NINTENDO) return *sheet = SHEET_PAD, pad_crc[shown];
    if (shown == g) return 0;
    char name[48];
    nx_name(shown, style, name, sizeof name);
    if (!nx_has(name)) nx_name(shown, 0, name, sizeof name);  /* that icon lacks the style: the plain one */
    return gaiji_crc(name);
}

/* The map's zoom slider asks for the right stick in this style, in the lens of its magnifying glass. */
static int zoom_knob(uint32_t crc) {
    static uint32_t knob;
    if (!knob) knob = gaiji_crc("gaiji_rst_s010");
    return crc == knob;
}

/* The icon to show for a Switch icon name the game asked for, or 0 to leave it; *sheet: which sheet it is in. */
static uint32_t gaiji_swap(uint32_t crc, int *sheet) {
    const int i = nx_find(crc);
    if (i < 0) return 0;  /* not a button: one of the game's own icons */
    int g = nx_names[i].glyph, style = nx_names[i].style, row = glyphs[g].row;
    sets_ready();
    const Bound *use = keys_now(battle_active());  /* the keys in use now */
    if (!FLAG_GET(using_pad)) {
        /* the title's Continue: its hint's X Delete shows the X key, which deletes there (savefs.c; the X key is
         * the game's Minus elsewhere, so the X button's own key would be another; owner, 2026-11-17) */
        static int in_x = -2;
        if (in_x == -2) in_x = input_by_id("X");
        if (row == in_x && savefs_diary_open() && scene_on_title())
            return *sheet = SHEET_KEY, gaiji_crc(key_gaiji(SDL_SCANCODE_X));
        /* the room list (local play started, not in a room): its guide's R Network Settings (diaryrows.c) is F4 on a
         * keyboard (window.c), so its icon shows F4 there (owner, 2026-11-20) */
        static int in_rr = -2;
        if (in_rr == -2) in_rr = input_by_id("R");
        if (row == in_rr && ldn_active() && !ldn_in_room())
            return *sheet = SHEET_KEY, gaiji_crc(key_gaiji(SDL_SCANCODE_F4));
        /* the map: the wheel zooms, as the right stick does on a controller (bindings_read), so its hint and the knob of
         * the zoom's slider show the wheel; the knob, which has arrows of its own, the one without (owner, 2027-01-01) */
        if ((g == G_RSTICK || g == G_RSTICK_UPDOWN) && mousemenu_map() && !mousemenu_mirapo() && !mousemenu_map_pin())
            return *sheet = SHEET_KEY, gaiji_crc(zoom_knob(crc) ? key_gaiji(MOUSE_BIND_MIDDLE) : WHEEL_ICON);
        /* the row's first key that has an icon, else its mouse part (the keyboard first: owner, 2026-11-13); in
         * battles the mouse first (owner, 2026-11-13: you attack and aim with the mouse there, so the hint shows
         * the mouse button, not U or O). Groups (a stick, the whole D-pad) keep the Switch icon: the keyboard sheet
         * has none for a set of keys */
        const int battle = battle_active() != 0;
        int mouse_now[BMOUSE_PARTS];  /* a copy, as in bindings_read */
        host_lock(&sets_lock);
        memcpy(mouse_now, mouse_map[battle ? SET_BATTLE : SET_FIELD], sizeof mouse_now);
        host_unlock(&sets_lock);
        const int *mouse = mouse_now;
        /* the battle's Stopwatching menu: Switch enemy is R, and ZR does it too. When every key of R is also an A
         * key (the default battle set's E), pressing it chooses the menu's line instead, so the hint shows ZR's key,
         * the one that works there (the owner's F; owner, 2026-11-15) */
        static int in_a = -2, in_r, in_zr;
        if (in_a == -2) in_a = input_by_id("A"), in_r = input_by_id("R"), in_zr = input_by_id("ZR");
        if (battle && row == in_r && in_a >= 0 && in_zr >= 0 && mousemenu_stopwatch()) {
            int clash = 1, any = 0;
            for (int k = 0; k < BIND_KEYS; k++) {
                int sc = use[in_r].keys[k];
                if (!sc) continue;
                any = 1;
                if (sc != use[in_a].keys[0] && sc != use[in_a].keys[1]) clash = 0;
            }
            if (any && clash && (use[in_zr].keys[0] || use[in_zr].keys[1])) row = in_zr;
        }
        /* and L (switch ally there) shows the left stick press's key, which presses it there (bindings_read) */
        static int hl = -2, hls;
        if (hl == -2) hl = input_by_id("L"), hls = input_by_id("LS_PRESS");
        if (battle && row == hl && hls >= 0 && mousemenu_stopwatch() && !use[hl].keys[0] && !use[hl].keys[1] &&
            (use[hls].keys[0] || use[hls].keys[1]))
            row = hls;  /* only when L has no key of its own: else its own key shows */
        int has_key = 0;
        for (int pass = 0; row >= 0 && pass < 2; pass++) {
            if (pass == !battle) {  /* the mouse: pass 0 in battles, pass 1 when exploring */
                for (int p = 0; p < BMOUSE_PARTS; p++)
                    if (mouse[p] == row) return *sheet = SHEET_KEY, gaiji_crc(key_gaiji(mouse_code[p]));
            } else {
                for (int k = 0; k < BIND_KEYS; k++) {
                    const char *name = use[row].keys[k] ? key_gaiji(use[row].keys[k]) : NULL;
                    has_key |= use[row].keys[k] != 0;
                    if (name) return *sheet = SHEET_KEY, gaiji_crc(name);
                }
            }
        }
        /* nothing bound to it (a key without an icon of its own keeps the Switch icon): N/A (owner, 2026-11-15) */
        if (row >= 0 && !has_key && na_ready()) return *sheet = SHEET_KEY, na_crc(GAIJI_NA_KEY);
        return 0;
    }
    int shown = g;
    if (row >= 0) {
        if (use[row].pad == PAD_NONE && na_ready())  /* no pad input bound to it: N/A, in the hints' style */
            return *sheet = SHEET_KEY, na_crc(hint_style() == STYLE_PLAYSTATION ? GAIJI_NA_PS
                                              : hint_style() == STYLE_XBOX      ? GAIJI_NA_XBOX
                                                                                : GAIJI_NA_NX);
        int p = glyph_for_pad(resolve(use[row].pad));
        if (p >= 0) shown = p;
    }
    return pad_icon(shown, g, style, sheet);
}

/* The keyboard, PlayStation and Xbox sheets' icons fill less of their cell than the Switch ones (more empty
 * border), so they are drawn this much larger, around the same centre. */
static float icon_scale(int sheet) {
    static float scale[3];
    if (!scale[SHEET_KEY]) {
        const char *k = getenv("YW4_KEY_ICON_SCALE"), *p = getenv("YW4_PAD_ICON_SCALE");
        scale[SHEET_NX] = 1.0f;
        scale[SHEET_KEY] = k && atof(k) > 0 ? (float)atof(k) : 1.5f;
        scale[SHEET_PAD] = p && atof(p) > 0 ? (float)atof(p) : 1.25f;
    }
    return scale[sheet];
}

/* The keyboard sheet's mouse icons fill more of their cell than its keys: at the keys' scale they looked too large
 * (owner, 2026-11-04: 1.3% smaller, 0.987; 2026-11-11: "still too large", 30% smaller again, 0.987 x 0.7). They get
 * this much of the keys' scale (YW4_MOUSE_ICON_SCALE); centred in the same place. */
static float mouse_icon_scale(uint32_t crc) {
    static uint32_t crcs[8];
    static float k;
    if (!k) {
        static const int ids[7] = {MOUSE_BIND_LEFT, MOUSE_BIND_RIGHT, MOUSE_BIND_MIDDLE, MOUSE_BIND_X1, MOUSE_BIND_X2,
                                   MOUSE_BIND_WHEEL_UP, MOUSE_BIND_WHEEL_DOWN};
        for (int i = 0; i < 7; i++) crcs[i] = gaiji_crc(key_gaiji(ids[i]));
        crcs[7] = gaiji_crc(WHEEL_ICON);
        const char *e = getenv("YW4_MOUSE_ICON_SCALE");
        k = e && atof(e) > 0 ? (float)atof(e) : 0.69f;
    }
    for (int i = 0; i < 8; i++)
        if (crcs[i] == crc) return k;
    return 1.0f;
}

/* A request's box: +4 x (left), +8 y (middle), +0xc and +0x10 its size, in pixels. */
typedef struct {
    int32_t x, y, h, w;
} Box;

static Box box_get(uint64_t req) {
    return (Box){(int32_t)ld32(req + 4), (int32_t)ld32(req + 8), (int32_t)ld32(req + 0xc), (int32_t)ld32(req + 0x10)};
}

/* What each request had from the game, by request address: a request changed once still holds our name and
 * box next frame if the game didn't write it again, and must be changed again from the game's. */
enum { REMEMBERED = 4096 };
static struct {
    uint64_t req;
    uint32_t game, shown;
    Box game_box, shown_box;
} remembered[REMEMBERED];

/* What the game asked for in a request, its icon's name and *box: its own also while the request still holds ours. */
static uint32_t request_asked(uint64_t req, Box *box) {
    const unsigned slot = (unsigned)(((req >> 3) * 2654435761u) % REMEMBERED);
    const uint32_t now = ld32(req);
    *box = box_get(req);
    if (remembered[slot].req != req || remembered[slot].shown != now ||
        memcmp(&remembered[slot].shown_box, box, sizeof *box))
        return now;
    *box = remembered[slot].game_box;
    return remembered[slot].game;
}

/* ---- the Soultimate's X + A on screen. Beside the move's name the fight shows X, a "+" and A, one under the other; the
 * help and story texts have them in a line (the game joins a command's icons with a "+"). With a button of the player's
 * own on the device in use (IN_SOUL), the two icons show that: two buttons in the two places; one in the middle, over the
 * "+"; of three, the last two take turns in A's place (there are only two icons to change). The pair is known by its place
 * (soul_pair). The icons seen in the last moments are kept for that, should the two ever come in different calls. */
enum { SOUL_TURN_MS = 900, SOUL_SEEN_MS = 100, SOUL_SEEN = 64 };
static struct {
    Box box;
    int is_a;
    uint64_t ms;
} soul_seen[SOUL_SEEN];
static unsigned n_soul_seen;

/* How many icons it is, 0 for the game's own X + A: a key's or mouse button's (*key), or the controller's (glyphs[]). */
static int soul_icons(int icons[COMBO_PARTS], uint32_t *key) {
    const char *name = NULL;  /* the mouse first, as gaiji_swap in battles */
    sets_ready();
    host_lock(&sets_lock);
    const Bound use = sets[SET_BATTLE][IN_SOUL];
    for (int p = 0; p < BMOUSE_PARTS && !name; p++)
        if (mouse_map[SET_BATTLE][p] == IN_SOUL) name = key_gaiji(mouse_code[p]);
    host_unlock(&sets_lock);
    if (FLAG_GET(using_pad)) {
        int n = 0;
        for (int p; n < COMBO_PARTS && (p = combo_part(use.pad, n)) != PAD_NONE; n++)
            if ((icons[n] = glyph_for_pad(resolve(p))) < 0) return 0;  /* a paddle: no sheet has an icon for it */
        return n;
    }
    for (int k = 0; k < BIND_KEYS && !name; k++)
        if (use.keys[k]) name = key_gaiji(use.keys[k]);
    static const char *of;
    static uint32_t crc;  /* of the name last asked for: the same one, frame after frame */
    if (name && name != of) of = name, crc = gaiji_crc(name);
    *key = crc;
    return name != NULL;
}

/* These X and A icons are an "X + A": A right under X (the fight's prompt: a box's height between their middles), or
 * after it on the same line with room for a "+" and its spaces between, 1.5 boxes. 1.7 at most: " or " takes 1.8, and
 * the shortest hint of a bar ("Pin") with the spaces to the next one 2.1 (measured on docs/compare/img/56, 61). */
static int soul_pair(Box x, Box a, int battle) {
    const int aside = 2 * x.x + x.w - (2 * a.x + a.w), under = a.y - x.y, gap = a.x - (x.x + x.w);
    if (battle && aside >= -x.w && aside <= x.w && 2 * under >= x.h && 4 * under <= 7 * x.h) return 1;
    return 4 * under >= -x.h && 4 * under <= x.h && 4 * gap >= -x.w && 10 * gap <= 17 * x.w;
}

/* X's place (0) or A's (1) in an "X + A", or -1 for any other icon; *mate: the other one's box. */
static int soul_place(uint32_t game, Box box, uint64_t ms, Box *mate) {
    const int i = nx_find(game), g = i < 0 ? -1 : nx_names[i].glyph;
    if (g != G_NORTH && g != G_EAST) return -1;
    const int battle = battle_active();
    for (unsigned k = 1; k <= SOUL_SEEN && k <= n_soul_seen; k++) {  /* the latest first */
        const unsigned s = (n_soul_seen - k) % SOUL_SEEN;
        if (ms - soul_seen[s].ms > SOUL_SEEN_MS) break;
        if (soul_seen[s].is_a == (g == G_EAST)) continue;
        const Box x = g == G_EAST ? soul_seen[s].box : box, a = g == G_EAST ? box : soul_seen[s].box;
        if (!soul_pair(x, a, battle)) continue;
        *mate = soul_seen[s].box;
        return g == G_EAST;
    }
    return -1;
}

static void gc_follow(void);  /* the PlayStation sheet's middle buttons, below */

int yw4_hook_gaiji_render(CPUState *ctx) {
    uint64_t main_base = *yw4_modules[YW4_MAIN].base;
    uint64_t sheets = ld64(main_base + 0x58654f8);
    uint32_t nsheets = ld32(main_base + 0x5865500);
    if (!sheets || nsheets < 5 || ctx->x[0] != ld64(sheets)) return 0;  /* only before sheet 0 */
    ready();
    gaiji_init();
    gc_follow();
    uint64_t ps = ld64(sheets), xbox = ld64(sheets + 8), key = ld64(sheets + 16);
    if (ps) st8(ps + 0x1c, (uint8_t)(FLAG_GET(using_pad) && hint_style() == STYLE_PLAYSTATION));
    if (xbox) st8(xbox + 0x1c, (uint8_t)(FLAG_GET(using_pad) && hint_style() == STYLE_XBOX));
    if (key) st8(key + 0x1c, 1);
    uint64_t reqs = ctx->x[2];
    uint32_t n = (uint32_t)ctx->x[3];
    int soul[COMBO_PARTS], nxa = 0;
    uint32_t soul_key = 0;
    int nsoul = soul_icons(soul, &soul_key);  /* the Soultimate's X + A: 0, the game's */
    const uint64_t ms = nsoul ? SDL_GetTicks() : 0;
    for (uint32_t i = 0; nsoul && i < n; i++) {
        Box box;
        const uint32_t game = request_asked(reqs + (uint64_t)i * 0x38, &box);
        const int k = game ? nx_find(game) : -1, g = k < 0 ? -1 : nx_names[k].glyph;
        if (g != G_NORTH && g != G_EAST) continue;
        const unsigned s = n_soul_seen++ % SOUL_SEEN;
        soul_seen[s].box = box, soul_seen[s].is_a = g == G_EAST, soul_seen[s].ms = ms, nxa++;
    }
    if (!nxa) nsoul = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t req = reqs + (uint64_t)i * 0x38;
        uint32_t now = ld32(req);
        if (!now) continue;
        unsigned slot = (unsigned)(((req >> 3) * 2654435761u) % REMEMBERED);
        Box box = box_get(req), asked_box, mate;
        uint32_t game = request_asked(req, &asked_box);
        Box game_box = asked_box;
        int sheet = SHEET_NX;
        uint32_t shown = 0;
        const int place = nsoul ? soul_place(game, asked_box, ms, &mate) : -1;
        if (place < 0) {
            shown = gaiji_swap(game, &sheet);
        } else if (place == 1 && nsoul == 1) {
            game_box.w = game_box.h = 0;  /* one button: nothing in A's place, it is in the middle */
        } else {
            if (nsoul == 1) game_box.x = (asked_box.x + mate.x) / 2, game_box.y = (asked_box.y + mate.y) / 2;
            const int part = place == 0 ? 0 : nsoul == 3 && ms / SOUL_TURN_MS % 2 ? 2 : 1, k = nx_find(game);
            shown = soul_key ? soul_key : pad_icon(soul[part], nx_names[k].glyph, nx_names[k].style, &sheet);
            if (soul_key) sheet = SHEET_KEY;
        }
        if (!shown) shown = game;
        Box shown_box = game_box;
        if (sheet != SHEET_NX) {
            float mk = sheet == SHEET_KEY ? mouse_icon_scale(shown) : 1.0f;
            float k = icon_scale(sheet) * mk;
            if (sheet == SHEET_KEY && zoom_knob(game)) k *= 0.75f;  /* a mouse, with the lens showing round it */
            int na = na_style(shown);  /* N/A in the keyboard sheet: the size of its style's own icons */
            if (na >= 0) k = na == GAIJI_NA_KEY ? icon_scale(SHEET_KEY) : na == GAIJI_NA_NX ? 1.0f : icon_scale(SHEET_PAD);
            /* the box is whole pixels of the HUD's 1080-line space: rounded to the nearest (the mouse icons were
             * rounded down while they were only 1.3% smaller, under half a pixel) */
            float round_add = 0.5f;
            (void)mk;
            shown_box.h = (int32_t)((float)game_box.h * k + round_add);
            shown_box.w = (int32_t)((float)game_box.w * k + round_add);
            shown_box.x = game_box.x - (shown_box.w - game_box.w) / 2;
        }
        if (shown != now) st32(req, shown);
        if (memcmp(&shown_box, &box, sizeof box)) {
            st32(req + 4, (uint32_t)shown_box.x), st32(req + 8, (uint32_t)shown_box.y);
            st32(req + 0xc, (uint32_t)shown_box.h), st32(req + 0x10, (uint32_t)shown_box.w);
        }
        remembered[slot].req = req, remembered[slot].game = game, remembered[slot].shown = shown;
        remembered[slot].game_box = asked_box, remembered[slot].shown_box = shown_box;
    }
    return 0;
}

/* ---- the PlayStation sheet's middle buttons (owner, 2026-11-13). The game ships only a PS4 sheet, so its Minus
 * icon (gaiji_bt09, at 104,104 in the 256 x 256 BC7 sheet) is the PS4 touchpad: the wrong button on every
 * PlayStation pad (auto battle is on Create on a DualSense, Share on a DualShock 4, Select on a PS3 pad), and its
 * Plus icon (gaiji_bt10, at 156,0) says OPTIONS, which a PS3 pad calls Start. Those cells are rewritten in the
 * game's memory for the pad in use, in the Options icon's style: the word above a small dark pill. Rows 0-23 are
 * our drawing (gaiji_create.h, from tools/yw4/gaiji_create.py: the word and the pill's top, which Options hides
 * under its word); rows 24-47 are the Options icon's own, from the same texture, so no game art is in the repo.
 *
 * The first time, before the texture's first upload (gpu.c), the sheet is known by the touchpad icon's blocks (a
 * fingerprint); its Options top half is kept here then, to put back. After that the hint hook (game thread) writes
 * the cells again when the PlayStation model changes, and tells the GPU layer (gpu_note_written), which uploads the
 * texture again. Before each such write the cells must still be what we wrote (else the memory is something else
 * now and is left alone). */
#include "gpu.h"

enum { GC_CELL = 48, GC_TOP = 24, GC_ROW = GC_CELL / 4 * 16, GC_HALF = GC_TOP / 4 * GC_ROW };
static uint8_t *gc_texels;  /* the sheet's storage once found (set once, by the GPU thread) */
static TexLayout gc_layout;
static uint8_t gc_options_top[GC_HALF], gc_body[GC_HALF];  /* bt10's own rows 0-23 and 24-47 */
static int gc_model;                                       /* the model the cells are written for (3, 4, 5) */
static uint64_t gc_print9, gc_print10;                     /* what the cells hold now */

/* The Xbox sheet: an Xbox 360 pad's Back and Start (a left and a right triangle) in place of View and Menu, in the
 * middle 6 x 4 blocks of the two circle icons (x 12-35, y 16-31 of the cell; the circle's edge stays the game's).
 * Found the same way (the View icon's fingerprint); the game's own middles are kept, to put back for other pads. */
enum { XB_X = 12, XB_Y = 16, XB_W = 24, XB_H = 16, XB_SIZE = XB_W / 4 * XB_H / 4 * 16 };
static uint8_t *gc_xb_texels;
static TexLayout gc_xb_layout;
static uint8_t gc_xb_view[XB_SIZE], gc_xb_menu[XB_SIZE];
static int gc_xb_mode = -1;  /* written for: 1 an Xbox 360 pad, 0 others (the game's View and Menu) */
static uint64_t gc_xb_print9, gc_xb_print10;

int bindings_ps_model(void) { return FLAG_GET(ps_model); }
int bindings_xbox360(void) { return FLAG_GET(xbox360); }

static uint64_t gc_fnv(const uint8_t *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/* both cells for a model, into the sheet; their fingerprints kept */
static void gc_write(uint8_t *texels, int model) {
    uint8_t cell[2 * GC_HALF];
    const TexLayout *L = &gc_layout;
    int word9 = model == 3 ? GAIJI_WORD_SELECT : model == 4 ? GAIJI_WORD_SHARE : GAIJI_WORD_CREATE;
    memcpy(cell, gaiji_word_top[word9], GC_HALF);
    memcpy(cell + GC_HALF, gc_body, GC_HALF);
    tegra_write_region(L, texels, 0, 0, 104, 104, 0, GC_CELL, GC_CELL, 1, cell);
    gc_print9 = gc_fnv(cell, sizeof cell);
    memcpy(cell, model == 3 ? gaiji_word_top[GAIJI_WORD_START] : gc_options_top, GC_HALF);
    tegra_write_region(L, texels, 0, 0, 156, 0, 0, GC_CELL, GC_CELL, 1, cell);
    gc_print10 = gc_fnv(cell, sizeof cell);
    gc_model = model;
    fprintf(stderr, "yw4: hints: PlayStation sheet: %s and %s (PS%d)\n",
            model == 3 ? "SELECT" : model == 4 ? "SHARE" : "CREATE", model == 3 ? "START" : "OPTIONS", model);
}

static void xb_found(const TexLayout *L, uint8_t *texels);

void bindings_patch_sheet(const TexLayout *L, uint32_t nvn_format, uint8_t *texels) {
    if (texels && (nvn_format == 0x4D || nvn_format == 0x4E) && L->width == 620 && L->height == 620 && L->depth == 1 &&
        L->layers == 1 && !__atomic_load_n(&na_written, __ATOMIC_ACQUIRE)) {
        /* the keyboard sheet (known by its E key's blocks): the four N/A icons over cells the hints never show,
         * once, before its first upload */
        uint8_t cell[2 * GC_HALF];
        tegra_read_region(L, texels, 0, 0, 52, 156, 0, GC_CELL, GC_CELL, 1, cell);
        if (gc_fnv(cell, sizeof cell) == GAIJI_KEY_E_PRINT) {
            for (int i = 0; i < GAIJI_NAS; i++)
                tegra_write_region(L, texels, 0, 0, gaiji_na_at[i].x, gaiji_na_at[i].y, 0, GC_CELL, GC_CELL, 1, gaiji_na[i]);
            __atomic_store_n(&na_written, 1, __ATOMIC_RELEASE);
            fprintf(stderr, "yw4: hints: keyboard sheet: N/A icons written\n");
        }
        return;
    }
    if (!texels || (nvn_format != 0x4D && nvn_format != 0x4E) || L->width != 256 || L->height != 256 ||
        L->depth != 1 || L->layers != 1)
        return;
    uint8_t cell[2 * GC_HALF];
    tegra_read_region(L, texels, 0, 0, 104, 104, 0, GC_CELL, GC_CELL, 1, cell);
    uint64_t h = gc_fnv(cell, sizeof cell);
    if (h == GAIJI_XBOX_VIEW_PRINT && !__atomic_load_n(&gc_xb_texels, __ATOMIC_ACQUIRE)) xb_found(L, texels);
    if (h != GAIJI_TOUCHPAD_PRINT || __atomic_load_n(&gc_texels, __ATOMIC_ACQUIRE)) return;
    gc_layout = *L;
    tegra_read_region(L, texels, 0, 0, 156, 0, 0, GC_CELL, GC_CELL, 1, cell);
    memcpy(gc_options_top, cell, GC_HALF);
    memcpy(gc_body, cell + GC_HALF, GC_HALF);
    gc_write(texels, FLAG_GET(ps_model));  /* before the upload this is called from: nothing more to tell the GPU layer */
    __atomic_store_n(&gc_texels, texels, __ATOMIC_RELEASE);  /* only now may the hint hook write too */
}

static void xb_write(uint8_t *texels, int mode) {
    const TexLayout *L = &gc_xb_layout;
    const uint8_t *a = mode ? gaiji_xbox_back : gc_xb_view, *b = mode ? gaiji_xbox_start : gc_xb_menu;
    tegra_write_region(L, texels, 0, 0, 104 + XB_X, 104 + XB_Y, 0, XB_W, XB_H, 1, a);
    tegra_write_region(L, texels, 0, 0, 156 + XB_X, 0 + XB_Y, 0, XB_W, XB_H, 1, b);
    gc_xb_print9 = gc_fnv(a, XB_SIZE), gc_xb_print10 = gc_fnv(b, XB_SIZE);
    gc_xb_mode = mode;
    fprintf(stderr, "yw4: hints: Xbox sheet: %s\n", mode ? "Back and Start (Xbox 360)" : "View and Menu");
}

static void xb_found(const TexLayout *L, uint8_t *texels) {
    gc_xb_layout = *L;
    tegra_read_region(L, texels, 0, 0, 104 + XB_X, 104 + XB_Y, 0, XB_W, XB_H, 1, gc_xb_view);
    tegra_read_region(L, texels, 0, 0, 156 + XB_X, 0 + XB_Y, 0, XB_W, XB_H, 1, gc_xb_menu);
    gc_xb_print9 = gc_fnv(gc_xb_view, XB_SIZE), gc_xb_print10 = gc_fnv(gc_xb_menu, XB_SIZE);
    gc_xb_mode = 0;
    if (FLAG_GET(xbox360)) xb_write(texels, 1);  /* before the upload this is called from */
    __atomic_store_n(&gc_xb_texels, texels, __ATOMIC_RELEASE);
}

/* the Xbox sheet again when the pad changed between an Xbox 360 pad and others */
static void xb_follow(void) {
    uint8_t *texels = __atomic_load_n(&gc_xb_texels, __ATOMIC_ACQUIRE);
    const int x360 = FLAG_GET(xbox360);
    if (!texels || gc_xb_mode == x360) return;
    uint8_t a[XB_SIZE], b[XB_SIZE];
    tegra_read_region(&gc_xb_layout, texels, 0, 0, 104 + XB_X, 104 + XB_Y, 0, XB_W, XB_H, 1, a);
    tegra_read_region(&gc_xb_layout, texels, 0, 0, 156 + XB_X, 0 + XB_Y, 0, XB_W, XB_H, 1, b);
    if (gc_fnv(a, XB_SIZE) != gc_xb_print9 || gc_fnv(b, XB_SIZE) != gc_xb_print10) {
        fprintf(stderr, "yw4: hints: Xbox sheet changed under us; its icons are left as they are\n");
        __atomic_store_n(&gc_xb_texels, NULL, __ATOMIC_RELEASE);
        return;
    }
    xb_write(texels, x360);
    gpu_note_written((uint64_t)(uintptr_t)texels, tegra_total_size(&gc_xb_layout));
}

/* the hint hook, each frame: the cells again when the PlayStation model (or Xbox 360 or not) changed */
static void gc_follow(void) {
    xb_follow();
    uint8_t *texels = __atomic_load_n(&gc_texels, __ATOMIC_ACQUIRE);
    const int model = FLAG_GET(ps_model);
    if (!texels || gc_model == model) return;
    uint8_t cell[2 * GC_HALF];
    tegra_read_region(&gc_layout, texels, 0, 0, 104, 104, 0, GC_CELL, GC_CELL, 1, cell);
    uint64_t p9 = gc_fnv(cell, sizeof cell);
    tegra_read_region(&gc_layout, texels, 0, 0, 156, 0, 0, GC_CELL, GC_CELL, 1, cell);
    if (p9 != gc_print9 || gc_fnv(cell, sizeof cell) != gc_print10) {  /* not ours any more: leave it */
        fprintf(stderr, "yw4: hints: PlayStation sheet changed under us; its icons are left as they are\n");
        __atomic_store_n(&gc_texels, NULL, __ATOMIC_RELEASE);
        return;
    }
    gc_write(texels, model);
    gpu_note_written((uint64_t)(uintptr_t)texels, tegra_total_size(&gc_layout));
}

/* ---- the panel page */

static int row, col, capturing;
static uint64_t capture_since;
static int combo_held[COMBO_PARTS], combo_n;  /* the Soultimate's row waits: the buttons pressed so far */
/* The controller was used last (window.c used_pad): the binding rows keep to the controller column, so a pad can't
 * change or clear a keyboard key (owner, 2026-11-13). The keyboard and mouse still reach every column. */
static int pad_only;
void bindings_pad_only(int on) {
    pad_only = on;
    if (on && !capturing) col = BIND_KEYS;
}

int bindings_capturing(void) {
    if (capturing && SDL_GetTicks() - capture_since > 5000) capturing = 0;
    return capturing;
}
void bindings_cancel(void) { capturing = 0; }

void bindings_select(int r, int c) {
    int ids[NROWS], n = rows_shown(ids);
    if (capturing || r < 0 || r >= n) return;
    row = ids[r];
    if (c >= 0 && c < BIND_COLS) col = c;
    if (pad_only) col = BIND_KEYS;
}

void bindings_action(int action) {
    sets_ready();
    if (pad_only && !capturing) col = BIND_KEYS;
    int ids[NROWS], n = rows_shown(ids), at = place_of(row, ids, n);
    row = ids[at];
    int sens = row - SENS_ROW;  /* the sensitivity rows' axis */
    switch (action) {
    /* the ends stop the choice (no wrapping round: holding a direction stops at the last row) */
    case SETTINGS_UP: row = ids[at > 0 ? at - 1 : 0]; break;
    case SETTINGS_DOWN: row = ids[at < n - 1 ? at + 1 : n - 1]; break;
    case SETTINGS_LEFT:
    case SETTINGS_RIGHT:
        if (row == SET_ROW) {
            edit_set = !edit_set;
        } else if (row >= SENS_ROW && row < SENS_ROW + NMOUSE) {
            if (action == SETTINGS_LEFT && sens_index(sens) > 0) sens_choice[sens]--, settings_save();
            if (action == SETTINGS_RIGHT && sens_index(sens) < NSENS - 1) sens_choice[sens]++, settings_save();
        } else if (row == RUMBLE_ROW) {
            int next = !window_rumble_enabled();
            window_rumble_set_enabled(next);
            if (next) window_rumble_test();
            settings_save();
        } else if (row == LAYOUT_ROW) {
            nintendo_layout = !nintendo_layout, settings_save();
        } else if (row == WHEEL_ROW) {
            swheel_set_enabled(!swheel_enabled()), settings_save();
        } else if (row == RUN_ROW) {  /* the ends stop, as the sensitivities */
            int m = run_mode() + (action == SETTINGS_RIGHT ? 1 : -1);
            if (m >= 0 && m < RUN_MODES) run_mode_set(m), settings_save();
        } else if (row == NAMES_ROW) {
            FLAG_SET(list_actions, !list_actions), settings_save();
        } else if (row == B_ROW) {
            if (run_mode() != RUN_DEFAULT) run_b_jump_only_set(!run_b_jump_only()), settings_save();
        } else if (row == MOUSE_ROW || row == RUN_PAGE_ROW) {  /* these open their pages (gamemenu.c): nothing here */
        } else if (!pad_only) {  /* a pad stays on its own column */
            col = action == SETTINGS_LEFT ? (col > 0 ? col - 1 : 0) : (col < BIND_COLS - 1 ? col + 1 : BIND_COLS - 1);
        }
        break;
    case SETTINGS_ACCEPT:
        if (row == SET_ROW) {
            edit_set = !edit_set;
        } else if (row >= SENS_ROW && row < SENS_ROW + NMOUSE) {
            sens_choice[sens] = (sens_index(sens) + 1) % NSENS, settings_save();
        } else if (row == RUMBLE_ROW) {
            int next = !window_rumble_enabled();
            window_rumble_set_enabled(next);
            if (next) window_rumble_test();
            settings_save();
        } else if (row == LAYOUT_ROW) {
            nintendo_layout = !nintendo_layout, settings_save();
        } else if (row == WHEEL_ROW) {
            swheel_set_enabled(!swheel_enabled()), settings_save();
        } else if (row == RUN_ROW) {
            run_mode_set((run_mode() + 1) % RUN_MODES), settings_save();
        } else if (row == NAMES_ROW) {
            FLAG_SET(list_actions, !list_actions), settings_save();
        } else if (row == B_ROW) {  /* greyed out in DEFAULT, where B is the only way to run */
            if (run_mode() != RUN_DEFAULT) run_b_jump_only_set(!run_b_jump_only()), settings_save();
        } else if (row == RESET_ROW) {
            /* the exploring set back to the starting keys; the battle set to a copy of the exploring set */
            host_lock(&sets_lock);
            if (edit_set == SET_BATTLE) copy_exploring_to_battle();
            else reset_set(SET_FIELD);
            host_unlock(&sets_lock);
            settings_save();
        } else if (row == MOUSE_ROW || row == RUN_PAGE_ROW) {  /* these open their pages (gamemenu.c) */
        } else if (row == RUN_INPUT_ROW && run_mode() == RUN_DEFAULT) {  /* greyed out: it does nothing */
        } else {
            capturing = 1, capture_since = SDL_GetTicks(), combo_n = 0;
        }
        break;
    case SETTINGS_CLEAR:
        if (row >= SENS_ROW && row < SENS_ROW + NMOUSE) sens_choice[sens] = SENS_DEFAULT, settings_save();
        if (row == RUMBLE_ROW) {
            window_rumble_set_enabled(1);
            window_rumble_test();
            settings_save();
        }
        if (row == LAYOUT_ROW) nintendo_layout = 0, settings_save();
        if (row == NAMES_ROW) FLAG_SET(list_actions, 1), settings_save();
        if (row == WHEEL_ROW) swheel_set_enabled(1), settings_save();  /* back to its start: on */
        if (row == RUN_ROW) run_mode_set(RUN_DEFAULT), settings_save();  /* back to the game's */
        if (row == B_ROW && run_mode() != RUN_DEFAULT) run_b_jump_only_set(0), settings_save();
        if (row_input(row) < 0 || (row == RUN_INPUT_ROW && run_mode() == RUN_DEFAULT)) break;
        host_lock(&sets_lock);
        if (col < BIND_KEYS) sets[row_set(row_input(row))][row_input(row)].keys[col] = 0;
        else sets[row_set(row_input(row))][row_input(row)].pad = PAD_NONE;
        host_unlock(&sets_lock);
        settings_save();
        break;
    }
}

int bindings_capture_key(int scancode) {
    if (!bindings_capturing()) return 0;
    capturing = 0;
    if (col < BIND_KEYS) {  /* a key for a key column; the other key of the row cleared if it is the same */
        host_lock(&sets_lock);
        Bound *to = &sets[row_set(row_input(row))][row_input(row)];
        for (int k = 0; k < BIND_KEYS; k++)
            if (to->keys[k] == scancode) to->keys[k] = 0;
        to->keys[col] = scancode;
        host_unlock(&sets_lock);
        FLAG_SET(using_pad, 0);
        settings_save();
    }  /* a key while waiting for a gamepad input cancels */
    return 1;
}

/* A mouse part pressed while a key column waits: that part now presses this row's Switch input, in the set shown
 * (the mouse's own binding, mouse_map; the row's keys stay). The side buttons aren't bound (owner, 2026-11-13). */
static int capture_mouse_part(int part) {
    if (!bindings_capturing() || col >= BIND_KEYS || part < 0) return 0;
    capturing = 0;
    host_lock(&sets_lock);
    mouse_map[row_set(row_input(row))][part] = row_input(row);
    host_unlock(&sets_lock);
    FLAG_SET(using_pad, 0);
    settings_save();
    return 1;
}
int bindings_capture_mouse(int button) {
    return capture_mouse_part(button == SDL_BUTTON_LEFT ? BMOUSE_LEFT : button == SDL_BUTTON_RIGHT ? BMOUSE_RIGHT
                              : button == SDL_BUTTON_MIDDLE ? BMOUSE_MID : -1);
}
int bindings_capture_wheel(int y) { return capture_mouse_part(y > 0 ? BMOUSE_WHEEL_UP : BMOUSE_WHEEL_DOWN); }

/* ---- the Mouse buttons page (gamemenu.c) */
int bindings_mouse_get(int set, int part) {
    sets_ready();
    if (set < 0 || set >= NSETS || part < 0 || part >= BMOUSE_PARTS) return -1;
    host_lock(&sets_lock);
    int input = mouse_map[set][part];
    host_unlock(&sets_lock);
    return input;
}
void bindings_mouse_set(int set, int part, int input) {
    sets_ready();
    if (set < 0 || set >= NSETS || part < 0 || part >= BMOUSE_PARTS || input < -1 || input >= NINPUTS) return;
    host_lock(&sets_lock);
    mouse_map[set][part] = input;
    host_unlock(&sets_lock);
    settings_save();
}
/* the inputs a mouse part can press: the buttons and the D-pad (not a stick's directions) */
int bindings_mouse_choices(int *out, int max) {
    int n = 0;
    for (int i = 0; i < NINPUTS && n < max; i++)
        if (inputs[i].bit >= 0) out[n++] = i;
    return n;
}
int bindings_on_mouse_row(void) { return row == MOUSE_ROW; }
int bindings_on_run_row(void) { return row == RUN_PAGE_ROW; }
int bindings_run_page(void) { return __atomic_load_n(&run_page, __ATOMIC_RELAXED); }
void bindings_run_page_set(int open) {  /* opens on its first row; back in the list on the row that opened it */
    if (bindings_run_page() == open) return;
    capturing = 0;
    __atomic_store_n(&run_page, open, __ATOMIC_RELAXED);
    row = open ? RUN_ROW : RUN_PAGE_ROW;
}
int bindings_set_shown(void) { return edit_set; }

/* The Soultimate's row takes up to three buttons held together: each press adds one, the first let go ends it. */
static void combo_add(int pad) {
    if (!combo_takes(pad) || combo_n == COMBO_PARTS) return;
    for (int i = 0; i < combo_n; i++)
        if (combo_held[i] == pad) return;
    combo_held[combo_n++] = pad, capture_since = SDL_GetTicks();
}
static void combo_release(int pad) {
    if (!bindings_capturing() || row_input(row) != IN_SOUL || col != BIND_KEYS) return;
    int one = 0;  /* of these: not the press that opened the row, let go only now */
    for (int i = 0; i < combo_n; i++) one |= combo_held[i] == pad;
    if (!one) return;
    capturing = 0;
    host_lock(&sets_lock);
    sets[SET_BATTLE][IN_SOUL].pad = combo_of(combo_held, combo_n);
    host_unlock(&sets_lock);
    FLAG_SET(using_pad, 1), settings_save();
}
void bindings_capture_button_up(int button) { combo_release(button); }

int bindings_capture_button(int button) {
    if (!bindings_capturing()) return 0;
    if (row_input(row) == IN_SOUL && col == BIND_KEYS) return combo_add(button), 1;
    capturing = 0;
    if (col == BIND_KEYS) {
        host_lock(&sets_lock);
        bound[row_input(row)].pad = button;
        host_unlock(&sets_lock);
        FLAG_SET(using_pad, 1), settings_save();
    }
    return 1;
}

int bindings_capture_axis(int axis, int value) {
    if (bindings_capturing() && row_input(row) == IN_SOUL && col == BIND_KEYS) {
        /* the triggers. 0 always: the window's own trigger pages follow this pull and its end too (panel_pad_triggers) */
        if (value > 24000) combo_add(AXIS(axis, 1));
        else if (value < 8000) combo_release(AXIS(axis, 1));
        return 0;
    }
    if (!bindings_capturing() || col != BIND_KEYS || (value < 24000 && value > -24000)) return 0;
    capturing = 0;
    host_lock(&sets_lock);
    bound[row_input(row)].pad = AXIS(axis, value > 0);
    host_unlock(&sets_lock);
    FLAG_SET(using_pad, 1);
    settings_save();
    return 1;
}

/* The other Switch input that a key or gamepad input also presses, or -1. On a pad, Run sharing a button with one of
 * the game's is meant (no button is free; owner, 2026-11-18): not marked. */
static int also_used(int self, int key, int pad) {
    const Bound *with = sets[row_set(self)];
    for (int i = 0; i < NINPUTS; i++) {
        if (i == self) continue;
        for (int k = 0; k < BIND_KEYS; k++)
            if (key && with[i].keys[k] == key) return i;
        /* nor the Soultimate's buttons, which press nothing else while they do that (soul_read) */
        if (self == IN_SOUL || i == IN_SOUL) continue;
        if (pad != PAD_NONE && resolve(with[i].pad) == resolve(pad) && self != RUN_INPUT && i != RUN_INPUT) return i;
    }
    return -1;
}

static void input_title(int i, char *s, size_t n) {
    if (inputs[i].group[0] == 'B') snprintf(s, n, "%s", inputs[i].name);
    else snprintf(s, n, "%s %s", inputs[i].group, inputs[i].name);
}
void bindings_input_title(int i, char *s, size_t n) {
    if (i >= 0 && i < NINPUTS) input_title(i, s, n);
    else if (n) *s = 0;
}

/* The Soultimate's row with nothing set on a device (r's cells, under sets_lock): the game's own X + A, by the keys or
 * the controller buttons those two are on in battles, not a dash, since that is what does it (owner, 2027-01-01). */
static void soul_defaults(BindRow *r, const Bound *of) {
    const Bound *x = &sets[SET_BATTLE][IN_X], *a = &sets[SET_BATTLE][IN_A];
    int own_key = 0, xk = 0, ak = 0;
    for (int k = BIND_KEYS - 1; k >= 0; k--) {
        own_key |= of->keys[k] != 0;
        if (x->keys[k]) xk = x->keys[k];
        if (a->keys[k]) ak = a->keys[k];
    }
    for (int p = 0; p < BMOUSE_PARTS; p++) own_key |= mouse_map[SET_BATTLE][p] == IN_SOUL;
    if (!own_key && xk && ak) {
        size_t o = (size_t)snprintf(r->cells[0], BIND_NAME, "%s + ", key_shown(xk));
        if (o < BIND_NAME) snprintf(r->cells[0] + o, BIND_NAME - o, "%s", key_shown(ak));
    }
    if (of->pad == PAD_NONE && x->pad != PAD_NONE && a->pad != PAD_NONE)
        combo_name(combo_of((const int[2]){resolve(x->pad), resolve(a->pad)}, 2), 1, r->cells[BIND_KEYS], BIND_NAME);
}

/* An input's row: its two keys and its gamepad input, each marked when another input has it too. */
static void input_row(BindRow *r, int i) {
    memset(r, 0, sizeof *r);
    r->group = inputs[i].group, r->name = inputs[i].name, r->id = inputs[i].id;
    host_lock(&sets_lock);  /* only this file's own helpers below: key_name, pad_label, also_used */
    const Bound *of = &sets[row_set(i)][i];
    for (int k = 0; k < BIND_KEYS; k++) {
        snprintf(r->cells[k], BIND_NAME, "%s", key_shown(of->keys[k]));
        r->conflict[k] = also_used(i, of->keys[k], PAD_NONE) >= 0;
    }
    if (i == IN_SOUL) combo_name(of->pad, 1, r->cells[BIND_KEYS], BIND_NAME);
    else snprintf(r->cells[BIND_KEYS], BIND_NAME, "%s", pad_label(of->pad));
    r->conflict[BIND_KEYS] = also_used(i, 0, of->pad) >= 0;
    if (i == IN_SOUL) soul_defaults(r, of);
    host_unlock(&sets_lock);
}

/* One row of the page (not an input's: input_row). */
static void setting_row(BindRow *r, int id) {
    static const struct { int id; const char *group, *name; } names[] = {
        {SENS_ROW, "MOUSE", "HORIZONTAL"}, {SENS_ROW + 1, "MOUSE", "VERTICAL"},
        {MOUSE_ROW, "MOUSE", "BUTTONS"},  /* the overlay draws it as a way into its page */
        {WHEEL_ROW, "MOUSE", "SHORTCUT WHEEL"}, {RUMBLE_ROW, "CONTROLLER", "VIBRATION"},
        {LAYOUT_ROW, "CONTROLLER", "NINTENDO ICONS"}, {RUN_PAGE_ROW, "RUNNING", "PAGE"}, {RUN_ROW, "RUNNING", "MODE"},
        {B_ROW, "BUTTONS", "B BUTTON"}, {SET_ROW, "KEYS FOR", "SET"}, {NAMES_ROW, "BUTTONS", "LIST SHOWS"}};
    memset(r, 0, sizeof *r);
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (names[i].id == id) r->group = names[i].group, r->name = names[i].name, r->value = 1;
    const char *v = "";
    switch (id) {
    case SENS_ROW: case SENS_ROW + 1:
        snprintf(r->cells[0], BIND_NAME, "%sX", sens_values[sens_index(id - SENS_ROW)]);
        return;
    case MOUSE_ROW: v = "OPEN"; break;
    case WHEEL_ROW: v = swheel_enabled() ? "ON" : "OFF"; break;
    case RUMBLE_ROW: v = window_rumble_enabled() ? "ON" : "OFF"; break;
    case LAYOUT_ROW: v = nintendo_layout ? "ON" : "OFF"; break;
    case RUN_PAGE_ROW:  /* the page's two settings, for the row that opens it; B's only where it can be changed */
        if (run_mode() != RUN_DEFAULT) snprintf(r->cells[1], BIND_NAME, "%s", run_b_jump_only_active() ? "JUMP ONLY" : "JUMP + RUN");
        v = run_mode_name(run_mode());
        break;
    case RUN_ROW: v = run_mode_name(run_mode()); break;
    case B_ROW: r->disabled = run_mode() == RUN_DEFAULT, v = run_b_jump_only_active() ? "JUMP ONLY" : "JUMP + RUN"; break;
    case SET_ROW: v = edit_set ? "BATTLES" : "EXPLORING"; break;
    case NAMES_ROW: v = bindings_list_actions() ? "ACTIONS" : "BUTTONS"; break;
    case RESET_ROW: r->name = edit_set ? "COPY THE EXPLORING KEYS" : "RESET ALL TO THE STARTING KEYS"; return;
    }
    snprintf(r->cells[0], BIND_NAME, "%s", v);
}

int bindings_rows(BindRow *rows, int max, int *sel_row, int *sel_col, char *help, int help_size) {
    sets_ready();
    int ids[NROWS], shown = rows_shown(ids), n = shown < max ? shown : max;
    for (int i = 0; i < n; i++) {
        const int in = row_input(ids[i]);
        if (in < 0) setting_row(&rows[i], ids[i]);
        else input_row(&rows[i], in);
        if (ids[i] == RUN_INPUT_ROW) rows[i].disabled = run_mode() == RUN_DEFAULT;  /* greyed out where it does nothing (owner, 2026-11-18) */
    }
    *sel_row = place_of(row, ids, n), *sel_col = col;
    const int row = ids[*sel_row];  /* the one the texts below are about */
    char title[48], other[48];
    /* each: "WHAT IT IS|HOW TO CHANGE IT" (BIND_HELP_SPLIT): the overlay keeps the second part on its own line, in
     * the same place for every row (owner, 2026-11-18) */
    if (row >= SENS_ROW && row < SENS_ROW + NMOUSE) {
        int a = row - SENS_ROW;
        snprintf(help, (size_t)help_size,
                 "HOW FAST THE CAMERA TURNS %s WITH THE MOUSE: %sX (1.0X TO START), IN BOTH SETS. A CLICK IN THE "
                 "WINDOW GIVES THE MOUSE TO THE GAME, ALT TAKES IT BACK.|LEFT/RIGHT: CHANGE. DELETE OR X: BACK TO 1.0X.",
                 a ? "UP AND DOWN" : "LEFT AND RIGHT", sens_values[sens_index(a)]);
        return n;
    }
    if (row == MOUSE_ROW) {
        snprintf(help, (size_t)help_size,
                 "WHAT THE LEFT AND RIGHT BUTTONS, THE WHEEL PRESS AND TURNING THE WHEEL DO, FOR EXPLORING AND FOR "
                 "BATTLES.|ENTER OR CLICK: OPEN.");
        return n;
    }
    if (row == WHEEL_ROW) {
        snprintf(help, (size_t)help_size,
                 "WHILE EXPLORING, HOLD THE L KEY (1 TO START) AND POINT THE MOUSE AT A SHORTCUT, THEN LET GO TO USE IT. "
                 "LET GO IN THE MIDDLE TO USE NOTHING. L AND THE ARROW KEYS STILL WORK. NOW %s.|LEFT/RIGHT OR "
                 "ENTER/A: TOGGLE.",
                 swheel_enabled() ? "ON" : "OFF");
        return n;
    }
    if (row == RUMBLE_ROW) {
        snprintf(help, (size_t)help_size,
                 "WHETHER CONTROLLER VIBRATION AND HAPTICS ARE ENABLED: %s. WHEN TURNED ON, THE CONTROLLER RUMBLES FOR "
                 "A SECOND AS A TEST.|LEFT/RIGHT OR ENTER/A: TOGGLE.",
                 window_rumble_enabled() ? "ON" : "OFF");
        return n;
    }
    if (row == LAYOUT_ROW) {
        snprintf(help, (size_t)help_size,
                 "FOR NINTENDO-STYLE CONTROLLERS THAT THE GAME SEES AS AN XBOX CONTROLLER: %s. WHEN ON, THE BUTTON "
                 "ICONS SHOW THE LETTERS PRINTED ON YOUR CONTROLLER. THE BUTTONS KEEP THEIR PLACES.|LEFT/RIGHT OR "
                 "ENTER/A: TOGGLE.",
                 nintendo_layout ? "ON" : "OFF");
        return n;
    }
    if (row == RUN_PAGE_ROW) {
        snprintf(help, (size_t)help_size,
                 "HOW YOU RUN WHILE EXPLORING: THE RUNNING MODE, THE RUN KEY AND WHAT HOLDING B DOES.|ENTER OR CLICK: OPEN.");
        return n;
    }
    if (row == NAMES_ROW) {
        snprintf(help, (size_t)help_size, "%s|LEFT/RIGHT OR ENTER/A: CHANGE. DELETE OR X: BACK TO ACTIONS.",
                 list_actions ? "THIS LIST NAMES EACH BUTTON BY WHAT IT DOES. THE SWITCH BUTTON IT STANDS FOR IS SHOWN HERE "
                                "WHEN YOU CHOOSE A ROW."
                              : "THIS LIST NAMES EACH BUTTON AS ON THE SWITCH. WHAT IT DOES IS SHOWN HERE WHEN YOU CHOOSE "
                                "A ROW.");
        return n;
    }
    if (row == SET_ROW) {
        snprintf(help, (size_t)help_size,
                 "PICK WHICH CONTROLS TO SEE AND CHANGE: EXPLORING OR BATTLES.%s|"
                 "LEFT/RIGHT: SWITCH.",
                 battle_active() ? " A BATTLE IS ON NOW." : "");
        return n;
    }
    if (row == RUN_ROW) {
        static const char *const what[RUN_MODES] = {
            "THE GAME'S: HOLD B TO RUN, TAP B TO JUMP. THE RUN KEY DOES NOTHING.",
            "YOU ALWAYS RUN. HOLD RUN TO WALK.",
            "RUN TURNS RUNNING ON AND OFF. IT TURNS OFF WHEN A BATTLE STARTS.",
            "HOLD RUN TO RUN.",
            "PRESS RUN TO START RUNNING. LET GO OF THE STICK AND YOU WALK AGAIN."};
        snprintf(help, (size_t)help_size, "%s|LEFT/RIGHT: CHANGE. DELETE OR X: BACK TO DEFAULT.", what[run_mode()]);
        return n;
    }
    if (row == B_ROW) {
        snprintf(help, (size_t)help_size, "%s|%s",
                 run_mode() == RUN_DEFAULT ? "IN THE DEFAULT RUNNING MODE B IS THE ONLY WAY TO RUN: HOLD IT TO RUN, TAP IT TO JUMP."
                 : run_b_jump_only() ? "B ONLY JUMPS WHILE EXPLORING, HOWEVER LONG YOU HOLD IT. RUNNING FOLLOWS THE MODE ABOVE."
                                     : "TAP B TO JUMP, HOLD IT TO RUN, IN ADDITION TO THE MODE ABOVE.",
                 run_mode() == RUN_DEFAULT ? "PICK ANOTHER RUNNING MODE ABOVE TO CHANGE IT."
                                           : "LEFT/RIGHT OR ENTER/A: CHANGE. DELETE OR X: BACK TO JUMP + RUN.");
        return n;
    }
    if (row == RESET_ROW) {
        snprintf(help, (size_t)help_size, edit_set ? "MAKES THE BATTLE KEYS THE SAME AS THE EXPLORING KEYS.|ENTER OR A: COPY."
                                                   : "PUTS EVERY KEY AND GAMEPAD BUTTON BACK TO HOW IT STARTED.|ENTER OR A: "
                                                     "RESET.");
        return n;
    }
    int in = row_input(row);
    input_title(in, title, sizeof title);
    host_lock(&sets_lock);
    const Bound *of = &sets[row_set(in)][in];
    int key = col < BIND_KEYS ? of->keys[col] : 0, pad = col == BIND_KEYS ? of->pad : PAD_NONE;
    int o = also_used(in, key, pad);
    host_unlock(&sets_lock);
    if (o >= 0) input_title(o, other, sizeof other);
    /* the first part: ours say what they do here; the game's are left empty for the overlay (its action names) */
    char what[240] = "";
    if (in == RUN_INPUT) {  /* by the RUNNING mode below it */
        static const char *const by_mode[RUN_MODES] = {
            "OFF IN THE DEFAULT RUNNING MODE, WHERE B HOLDS TO RUN. PICK ANOTHER MODE ABOVE TO USE IT.", "HOLD TO WALK.",
            "PRESS TO START OR STOP RUNNING.", "HOLD TO RUN.", "PRESS TO RUN UNTIL YOU STOP."};
        if (run_mode() == RUN_DEFAULT) snprintf(what, sizeof what, "%s", by_mode[RUN_DEFAULT]);  /* names it already */
        else snprintf(what, sizeof what, "%s (RUNNING MODE: %s.)", by_mode[run_mode()], run_mode_name(run_mode()));
    }
    if (in == IN_SOUL)
        snprintf(what, sizeof what, "%s",
                 pad == PAD_NONE && !key ? "THE SOULTIMATE IN BATTLES, THE SWITCH'S X + A, ON A BUTTON OR BUTTONS OF YOUR OWN. "
                                           "WITH NOTHING SET HERE IT STAYS X + A."
                                         : "THE SOULTIMATE IN BATTLES, IN PLACE OF THE SWITCH'S X + A. ONCE ITS BUTTONS ARE "
                                           "ALL DOWN THEY DO NOTHING ELSE UNTIL YOU LET GO.");
    if (bindings_capturing() && in == IN_SOUL && col == BIND_KEYS)
        snprintf(help, (size_t)help_size,
                 "%s|HOLD ONE, TWO OR THREE BUTTONS TOGETHER, THEN LET GO. NOT THE STICKS' DIRECTIONS. A KEY CANCELS.", what);
    else if (bindings_capturing())
        snprintf(help, (size_t)help_size,
                 col < BIND_KEYS ? "%s|PRESS THE KEY OR CLICK MOUSE FOR %s NOW. A GAMEPAD BUTTON CANCELS."
                                 : "%s|PRESS THE GAMEPAD BUTTON, OR PUSH THE STICK OR TRIGGER, FOR %s NOW. A KEY CANCELS.",
                 what, title);
    else if (o >= 0)
        snprintf(help, (size_t)help_size, "%s|%s ALSO PRESSES %s. BOTH WORK, BUT THE GAME SEES THEM TOGETHER.", what,
                 col < BIND_KEYS ? key_shown(key) : pad_label(pad), other);
    else
        snprintf(help, (size_t)help_size, "%s|ENTER OR A: CHANGE. DELETE OR X: CLEAR.%s", what,
                 in == RUN_INPUT && run_mode() == RUN_DEFAULT ? " DISABLED WHILE RUNNING MODE IS DEFAULT."
                 : col == BIND_KEYS                          ? " BUTTONS ARE NAMED AS ON YOUR CONTROLLER."
                                                             : "");
    return n;
}

/* ---- the settings file */

int bindings_load_line(const char *name, const char *value) {
    for (int a = 0; a < NMOUSE; a++)
        if (!strcmp(name, sens_env[a])) {
            if (!getenv(name)) sens_choice[a] = sens_from(value);
            return 1;
        }
    if (!strcmp(name, "YW4_MOUSE_SENS")) {  /* the older single setting: both, unless set on their own */
        if (!getenv(name) && !getenv(sens_env[0])) sens_choice[0] = sens_from(value);
        if (!getenv(name) && !getenv(sens_env[1])) sens_choice[1] = sens_from(value);
        return 1;
    }
    if (!strcmp(name, "YW4_RUMBLE")) {
        if (!getenv(name)) window_rumble_set_enabled(!strcmp(value, "1") || !strcmp(value, "ON") || !strcmp(value, "on"));
        return 1;
    }
    if (!strcmp(name, "YW4_SHORTCUT_WHEEL")) {  /* the environment wins, as for the others */
        const char *v = getenv(name) ? getenv(name) : value;
        swheel_set_enabled(!strcmp(v, "1") || !strcmp(v, "ON") || !strcmp(v, "on"));
        return 1;
    }
    if (!strcmp(name, "YW4_KEYS_VERSION")) {  /* migrate_target_keys */
        keys_version = atoi(value);
        return 1;
    }
    if (!strcmp(name, "YW4_RUN_MODE")) {  /* run.c reads the environment itself, so it wins */
        if (!getenv(name)) run_mode_set(atoi(value));
        return 1;
    }
    if (!strcmp(name, "YW4_B_JUMP_ONLY")) {  /* as YW4_RUN_MODE */
        if (!getenv(name)) run_b_jump_only_set(atoi(value));
        return 1;
    }
    if (!strcmp(name, "YW4_CONTROLS_ACTIONS")) {  /* the environment wins */
        FLAG_SET(list_actions, is_on(getenv(name) ? getenv(name) : value));
        return 1;
    }
    if (!strcmp(name, "YW4_NINTENDO_LAYOUT")) {
        const char *e = getenv(name);  /* the environment wins, as for every setting */
        if (e) value = e;
        nintendo_layout = !strcmp(value, "1") || !strcmp(value, "ON") || !strcmp(value, "on");
        return 1;
    }
    ready();
    int set = SET_FIELD;
    if (!strncmp(name, "BATTLE_", 7)) {
        if (!battle_set_known) {
            battle_starting_set();  /* each BATTLE_ line then changes its own key */
            battle_set_known = 1;
        }
        set = SET_BATTLE, name += 7;
        battle_from_file = 1;  /* migrate_target_keys */
    }
    Bound *b = sets[set];
    for (int p = 0; p < BMOUSE_PARTS; p++)  /* the mouse's own lines: MOUSE_LEFT=Y, - for none */
        if (!strcmp(name, mouse_save[p])) {
            mouse_map[set][p] = strcmp(value, "-") ? input_by_id(value) : -1;
            return 1;
        }
    for (int i = 0; i < NINPUTS; i++) {
        char want[32];
        for (int k = 0; k < BIND_KEYS; k++) {
            snprintf(want, sizeof want, "KEY%d_%s", k + 1, inputs[i].id);
            if (!strcmp(name, want)) {
                if (set == SET_FIELD) file_keys = 1, file_run |= i == RUN_INPUT;  /* migrate_hints */
                int code = key_from_name(value), part = mouse_part(code);
                /* a mouse button in a key slot (files before the Mouse buttons page, 2026-11-13): it becomes the
                 * mouse's own binding and the slot is freed; the side buttons are dropped */
                if (part >= 0) mouse_map[set][part] = i, code = 0;
                else if (code == MOUSE_BIND_X1 || code == MOUSE_BIND_X2) code = 0;
                b[i].keys[k] = code;
                return 1;
            }
        }
        snprintf(want, sizeof want, "PAD_%s", inputs[i].id);
        if (!strcmp(name, want)) {
            b[i].pad = i == IN_SOUL ? combo_from_name(value) : pad_from_name(value);
            static const char *const old[4] = {"EAST", "SOUTH", "NORTH", "WEST"};
            if (set == SET_FIELD && i < 4 && !strcmp(value, old[i])) old_places |= 1u << i;  /* migrate_places */
            return 1;
        }
    }
    return 0;
}

void bindings_save(FILE *f) {
    sets_ready();
    fprintf(f, "# Controls: two keys (SDL key names) and one gamepad input per Switch input; - for none.\n"
               "# MOUSE_LEFT/RIGHT/MID/WHEEL_UP/WHEEL_DOWN: the Switch input that part of the mouse presses.\n"
               "# BATTLE_...: the same for battles.\n");
    for (int s = 0; s < NSETS; s++) {
        const char *pre = s == SET_BATTLE ? "BATTLE_" : "";
        for (int i = 0; i < NINPUTS; i++) {
            for (int k = 0; k < BIND_KEYS; k++)
                fprintf(f, "%sKEY%d_%s=%s\n", pre, k + 1, inputs[i].id, key_save_name(sets[s][i].keys[k]));
            char pad[80];
            combo_name(sets[s][i].pad, 0, pad, sizeof pad);
            fprintf(f, "%sPAD_%s=%s\n", pre, inputs[i].id, pad);
        }
        for (int p = 0; p < BMOUSE_PARTS; p++)
            fprintf(f, "%s%s=%s\n", pre, mouse_save[p], mouse_map[s][p] >= 0 ? inputs[mouse_map[s][p]].id : "-");
    }
    for (int a = 0; a < NMOUSE; a++) fprintf(f, "%s=%s\n", sens_env[a], sens_values[sens_index(a)]);
    fprintf(f, "YW4_RUMBLE=%d\n", window_rumble_enabled());
    fprintf(f, "YW4_SHORTCUT_WHEEL=%d\n", swheel_enabled());
    fprintf(f, "YW4_NINTENDO_LAYOUT=%d\n", nintendo_layout);
    fprintf(f, "YW4_CONTROLS_ACTIONS=%d\n", list_actions);
    fprintf(f, "YW4_RUN_MODE=%s\n", run_mode_save(run_mode()));
    fprintf(f, "YW4_B_JUMP_ONLY=%d\n", run_b_jump_only());
    fprintf(f, "YW4_KEYS_VERSION=%d\n", keys_version);  /* migrate_target_keys: done for this file */
}
