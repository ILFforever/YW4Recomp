/* The in-game overlay (2026-11-05): a side panel over the paused game, opened by the overlay button (Escape;
 * the touchpad on PlayStation pads, Share on Xbox Series, Capture on Switch Pro; Back + Start on any pad). Its
 * items: Resume; Settings, Controls and Overlay, each with its page beside the panel (the player's settings by
 * section, settings.h; the bindings as a table, bindings.h; the performance HUD's form, corner and parts, with a
 * preview); Report a bug (two pages the player fills in: what's wrong, what happened, how often, what to attach;
 * saving and sending come next); Exit game (with a popup to confirm). Opening it pauses the game (the game's own
 * pause, its screen hidden: pause.c), Resume or the overlay button again resumes. Its look is the design on the
 * canvas https://claude.ai/artifact/DpV5n3eHezBdAMY2aQUgPg (Main.dc.html), drawn 1:1 in the design's units by
 * gamemenu_draw (ui.h); window.c puts it over the paused picture and feeds it input. Why so: decision 0053. */
#ifndef YW4_GAMEMENU_H
#define YW4_GAMEMENU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ui.h"

/* GM_CHEATS: shown only while cheats are allowed (cheats.h); the keys and the mouse pass over it otherwise */
/* GM_ONLINE: the Online tab (decision 0082): our servers, Ark Swap / Blasters public or private, the profile */
/* GM_ARKS: the Virtual Ark page (decision 0095): the Arks the game knows, one to hold to Ark Scan (nfc.h). Not in the
 * side panel (owner, 2027-01-01): it stands alone, opened from Ark Scan (window.c), and back is back to the game. */
enum { GM_RESUME, GM_SETTINGS, GM_CONTROLS, GM_ONLINE, GM_PERF, GM_CHEATS, GM_BUG, GM_TITLE, GM_EXIT, GM_ITEMS, GM_ARKS = GM_ITEMS };
/* a key: the Virtual Ark page, and the card that points at it (the Arks are keys) */
#define GAMEMENU_ICON_ARK \
    "<path d=\"M4 15.5a4 4 0 1 0 8 0a4 4 0 1 0-8 0M11 12.7L20 4M16 7.8l2.6 2.6M13.4 10.3l1.9 1.9\"/>"
/* GM_BACK: one step back (B, Escape, Backspace, the right mouse button): a page to the side panel, the side panel
 * to the game. GM_LEAVE: as GM_BACK on a page (older recordings' A key). GM_PREV / GM_NEXT: the page's previous /
 * next section (LB / RB, LT / RT, Q / E). Lists stop at their ends. */
/* GM_CLEAR: clear a binding (X, Delete). GM_ALT (P or H, Y / Triangle): on the Settings page Preview, in the
 * preview the bar hidden or shown. */
enum { GM_UP, GM_DOWN, GM_LEFT, GM_RIGHT, GM_ACCEPT, GM_BACK, GM_LEAVE, GM_PREV, GM_NEXT, GM_CLEAR, GM_ALT,
       GM_L2, GM_R2 };  /* in the Ark Book alone: elsewhere the triggers are GM_PREV and GM_NEXT */

/* Preview (owner, 2026-11-06, canvas https://claude.ai/artifact/KvDDHw4thzRqDvzKWnBFn9 board B): from the Settings
 * page, the game runs again (the player held still) with a bar at the bottom holding the chosen section's graphics
 * settings, so each change shows live; Back pauses again and returns to the Settings page. While it shows, the
 * window draws only gamemenu_preview_rect's part of the overlay (design units: x, y, w, h; w 0: nothing) over
 * the live picture. */
int gamemenu_previewing(void);
/* The preview's bar hidden (H / the controller's button): only a small rounded chip shows ("Show bar"), so the
 * window blends it over the picture as the quick look, instead of copying its rectangle with the corners. */
int gamemenu_preview_bar_hidden(void);
/* F2's quick look (keyboard): the Controls page's keyboard Overview alone over the running game, not paused; drawn
 * like the preview (only gamemenu_preview_rect's part). F2 again hides it, opening the overlay too. */
int gamemenu_peeking(void);
void gamemenu_peek_toggle(void);
/* The mouse over the quick look (the overlay's design units): the key under it shows in the detail bar. */
void gamemenu_peek_point(float x, float y);
void gamemenu_peek_click(float x, float y);  /* a click on the quick look: its mode switch */
void gamemenu_peek_mode_step(int d);  /* the quick look's mode: -1 back, +1 on, round (a short press of View / Create / Minus) */
void gamemenu_preview_rect(float r[4]);
/* The Controls page's controller view (2026-11-12): the pad as the connected controller's style draws it, its bound
 * buttons lit and named; shown instead of the keyboard view when the controller was used last (GameMenuInfo.pad),
 * also as the quick look, which a controller toggles by holding View / Create / Minus (window.c).
 * gamemenu_held: what is held now on the real keyboard (SDL's key state by scancode), the mouse (SDL's button mask)
 * and the controller (a mask of the parts below, by their place on the pad): on those two views and in the quick
 * look what is pressed lights up on the drawing. Called each time the window polls. */
enum { GM_PAD_ZL, GM_PAD_L, GM_PAD_ZR, GM_PAD_R, GM_PAD_LS, GM_PAD_RS, GM_PAD_DPAD, GM_PAD_SOUTH, GM_PAD_EAST, GM_PAD_WEST,
       GM_PAD_NORTH, GM_PAD_MINUS, GM_PAD_PLUS, GM_PAD_SHARE, GM_PAD_MIC };
void gamemenu_held(const bool *keys, uint32_t mouse, uint32_t parts);

/* Name entry (2026-11-07, canvas board N1): the game's software keyboard (swkbd.c) asks for a name and waits; the
 * overlay shows only a popup with the game's question (title), a field of at most max_chars letters and OK. Typing
 * starts at once; Enter, OK or a pad's A finishes it (empty: fallback). gamemenu_prompt_take: 1 and the name once
 * it is finished (the overlay is closed again then). While it shows, gamemenu_open() is 1. */
void gamemenu_prompt_begin(const char *title, int max_chars, const char *fallback);
/* Before begin: at least min_chars letters (OK greyed out until then); cancel: a Cancel button (Esc, B). */
void gamemenu_prompt_options(int min_chars, int cancel);
void gamemenu_prompt_cancel(void);
/* 0 still open, 1 answered (out), 2 cancelled */
int gamemenu_prompt_take(char *out, size_t n);
/* The same popup opened by the overlay itself, over its Settings page (General > Player name): the field starts with
 * initial, has Cancel, and on OK done() gets the text (empty: fallback); the overlay stays open on the page. */
void gamemenu_name_edit(const char *title, int max_chars, const char *fallback, const char *initial,
                        void (*done)(const char *name));
/* The same popup with a message instead of a field, and OK (a pad's A or B, Enter, Escape); taken the same way. */
void gamemenu_message_begin(const char *title, const char *body);
int gamemenu_prompting(void);
/* The name entry just begun came from the old F1 panel (settings.c): when it ends (answered or cancelled) the
 * overlay closes again and the panel comes back, instead of the overlay staying open. */
void gamemenu_prompt_return_to_panel(void);
/* The same popup with a list to choose from (the New Game slot picker, savefs.c): the question, then up to 12 rows,
 * `sel` chosen first. Up / Down, the wheel or hovering choose; A, Enter, OK or a click picks. No Cancel.
 * gamemenu_choice_take: -1 while it is open, then the row picked (once). While it shows, gamemenu_open() is 1. */
void gamemenu_choice_begin(const char *title, const char *body, const char *const *rows, int n, int sel);
int gamemenu_choice_take(void);
/* The same list in the Diary's look (New Game on the title, savefs.c): a slot per row as the game's Diary rows, the
 * chosen one's page on the right, and a last row `back` ("Back to the title"; NULL: no such row, Back does nothing).
 * Taken with gamemenu_choice_take: the slot's row, or n for `back`. */
typedef struct {
    char name[40];  /* the recorder, "" for an empty slot */
    char date[32];  /* "11/17/2026  7:35", "" for an empty slot */
    char play[24];  /* "036:40:09" */
} GameMenuDiaryRow;
void gamemenu_diary_begin(const char *title, const GameMenuDiaryRow *rows, int n, int sel, const char *back);
/* A yes / no question over that Diary (its page stays, dimmed): rows 0 `no` and 1 `yes`, taken with
 * gamemenu_choice_take; Back answers no. */
void gamemenu_diary_confirm(const char *title, const char *body, const char *no, const char *yes);
/* An answered Diary list or question stays on screen (no flicker before the next one): this closes it, when the
 * game goes on (a slot taken, or back to the title). */
void gamemenu_diary_end(void);
/* 1 while that Diary list or its question shows (the keys bound to the game's A, B, up and down work on it: window.c) */
int gamemenu_diary_showing(void);
/* The focused text field's box in design units (x, y, w, h) and the caret's x, for the system's IME
 * (SDL_SetTextInputArea); 0 when no field is focused. */
int gamemenu_text_rect(float r[4], float *caret_x);

int gamemenu_open(void);       /* the overlay is open (its panel shows, or a page it opened) */
/* The popup just begun shows over the running game, see-through (the New Game slot list: the title goes on behind
 * it), not over a kept picture; until it closes. */
void gamemenu_live_popup(void);
int gamemenu_live(void);
/* the live popup's area in the design's units (x, y, w, h): only that part is blended over the game */
void gamemenu_live_rect(float r[4]);
void gamemenu_toggle(void);    /* the overlay button: open, or close and resume */
/* LEGACY MENUS off (settings.h): F1, F2 and F3 open the overlay straight on GM_SETTINGS, GM_CONTROLS or GM_PERF
 * (pausing the game); the same key on its own page closes it and resumes. */
void gamemenu_open_page(int item);
int gamemenu_book(void);    /* 1: the Ark Book shows (arkshow.h): the window draws it over the overlay, in 3D */
void gamemenu_tick(void);   /* the window's thread, each time the input is read: the book opens, turns and closes by itself */
void gamemenu_action(int action);  /* GM_UP... while it is open and no settings page covers it */
/* The mouse at (x, y) in the design's units (1600 x 900 for 16:9): button 0 moved (hovering chooses), 1 the left
 * button pressed (as Enter on what is under it), 3 the right one (back, as Escape), 4 moved with the left one held
 * (a slider follows it). gamemenu_wheel: the wheel (dy > 0 up) moves the selection one row a notch, as Up / Down. */
void gamemenu_mouse(float x, float y, int button);
void gamemenu_wheel(int dy);
/* Draw it again (the hints changed between keyboard and controller). */
void gamemenu_refresh(void);
/* Changes each time what the overlay shows changes (window.c draws it again then); `now` in ms, for the
 * "Screenshot saved" note, which shows 1.6 s. */
uint32_t gamemenu_look(uint64_t now);

/* What the overlay shows besides its own state. pad: the hints name 0 the keyboard's keys, 1 a pad's (A, B),
 * 2 a PlayStation pad's (Cross, Circle); close: the overlay button's name on it. */
typedef struct {
    int hud_on;
    const char *version;  /* "0.7.0" */
    int pad;
    const char *close;
    const char *pad_name;  /* the connected controller (the Controls page), NULL: none */
    int pad_mic;           /* it has a mic button (a DualSense): the HUD's button on the controller view */
    const uint8_t *logo;  /* the game's icon (RGBA, logo_w x logo_h), NULL: none */
    int logo_w, logo_h;
    uint64_t now;  /* ms */
    const uint8_t *picture;  /* the paused game without the overlay (RGBA, picture_w x picture_h): the HUD's preview */
    int picture_w, picture_h;
    float fps, shown_fps;  /* the preview: the game's frame rate; frames shown with frame generation (0: off) */
} GameMenuInfo;

/* Draws the overlay over what is in c (the paused picture): the tint, the side panel, the key hints, the note,
 * the exit popup. c's design width is c->w / c->s (1600 for 16:9; wider pictures widen the hint bar). */
void gamemenu_draw(const UiCanvas *c, const GameMenuInfo *info);

/* The overlay hasn't shown for a while: gives back the pictures it kept (present thread). */
void gamemenu_rest(void);
/* A key while the Ark Book's search is typed in that isn't for the text: the typing ends and the action follows. 0: it isn't
 * being typed in. */
int gamemenu_search_key(int action);
/* 1, once: an Ark of the book was used, its prizes are past and Ark Scan waits again: the book opens by itself (owner, 2027-01-03). */
int gamemenu_book_again(uint64_t now);
/* Backspace (del: Delete) on the Ark Book's search, not typed in: takes out the tag under the mouse, or the chosen one; Backspace
 * also the last letter, and typing goes on there, or the last tag. 0: it isn't on the search. */
int gamemenu_search_erase(int del);
/* An editing key (TI_, textin.h) while it is typed in: the cursor goes in between the tags too, left of the text. held: the key
 * repeats. 0: the key is the text's. */
int gamemenu_search_edit(int op, int held);
/* Before text is typed: with the cursor in between the tags it goes to the end of the text, there is none to type there. */
void gamemenu_search_type(void);
#endif
