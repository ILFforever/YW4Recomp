/* The mouse in the game's menus (the Yo-kai Pad and the pages it opens). mousemenu.c */
#pragma once

#include <stdint.h>

/* Returns 1 while the Yo-kai Pad or any of its sub-pages is open, 0 otherwise. */
int mousemenu_open(void);

/* Returns 1 while none of the menus followed here is up: no Pad, map, conversation (shops open from one) or
 * battle Stopwatching menu. Naviwoof Guide doesn't count: a small window in the middle, the field's HUD round it stays
 * in place (owner, 2027-01-01). The HUD at the screen's edges (gpu_draw.c) uses it. */
int mousemenu_field(void);

/* Returns 1 during a conversation (the talk window, from its first focus until the field's HUD comes back): the
 * mouse works it as a menu (bindings.c): the wheel moves between choices, left confirms, right cancels. */
int mousemenu_talking(void);
/* Returns 1 while the map is open: moving the mouse pans it (the left stick, window.c), the wheel zooms (the
 * right stick, bindings.c). */
int mousemenu_map(void);
/* Returns 1 while Mirapo's small screen is up over the map: the mouse works it as a menu instead (no panning, the
 * wheel steps its rows, left confirms, right goes back). */
int mousemenu_mirapo(void);
/* Returns 1 while the map's Map Pin row is up: the mouse works it sideways (no panning, the wheel steps the pins left
 * and right, left places the pin, right goes back). */
int mousemenu_map_pin(void);
/* The field HUD's shortcut cross was updated (shortcutwheel.c): the field is back, so a map closed without the field's
 * menu focusing again (Mirapo's list backed out of) stops counting as open. */
void mousemenu_field_hud_seen(void);
/* Returns 1 while Naviwoof Guide's row of pins is up: the wheel steps left and right (bindings.c). */
int mousemenu_naviwoof(void);
/* Returns 1 while the battle's Stopwatching menu or a page it opened is up: the clicks confirm and go back. */
int mousemenu_stopwatch(void);
/* Which of them took the focus last: 0 the menu itself, 1 Items, 2 Switch Members. */
int mousemenu_stopwatch_page(void);
/* Returns 1 while a Yes / No box with its buttons side by side has the focus: the wheel steps left and right. */
int mousemenu_sideways(void);
/* Returns 1 while Blasters' chat is open (it moves on the D-pad only): the keys'
 * left stick presses the D-pad instead, with the field set's keys (bindings.c). Mouse on or off. */
int mousemenu_dpad_menu(void);
/* Returns 1 while Blasters' R menu has its Field Camera row highlighted: A steps it right (bindings.c). */
int mousemenu_r_menu_camera_row(void);

/* Returns 1 once the title's main list has come up (New Game, Continue, ...), not during the logo and intro movies
 * before it: the title's blurred sides (gpu_draw.c). Stays 1 in the game; pause.c clears it as the title opens. Mouse
 * on or off. */
int mousemenu_title_list(void);
void mousemenu_title_forget(void);

/* Returns 1 when YW4_MOUSE_LOG=1 or YW4_MOUSE_SCRIPT is set. */
int mousemenu_log_on(void);

/* The window's thread, on a mouse wheel event: +1 up, -1 down. Returns 1 when a menu is open and takes it. */
int mousemenu_wheel(int dir);

/* The window's thread, once per input update: the mouse at (mx, my) relative to the picture's top-left, in a
 * picture of w x h window points (the window minus its black bars), its buttons (SDL masks). Returns Switch button bits to add to the game's input (D-pad steps, A, B).
 * *want_cursor: 1 while a supported menu is open (show the cursor: no relative mouse), 0 otherwise. */
uint64_t mousemenu_update(float mx, float my, int w, int h, uint32_t mouse_buttons, int *want_cursor);

