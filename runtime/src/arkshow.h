/* The Ark Book in the game (docs/decisions/0096-ark-book.md): what is open, what moves, and its pages' pictures. arkshow.c
 *
 * Three threads meet here: the window's (keys, the mouse, arkshow_tick), the present's (arkshow_draw) and a painter of its
 * own, which draws the open spread's pages sharp for the window and with what was used, while the made ones show. */
#ifndef YW4_ARKSHOW_H
#define YW4_ARKSHOW_H
#include <stdint.h>

#include "arkbook.h"
#include "vk.h"

void arkshow_open(void);   /* from the closed cover; the list must have been read (arks_count) */
void arkshow_close(uint32_t send);  /* folds it up; send: the Ark to hold to the reader once it is shut, 0: none */
void arkshow_drop(void);   /* gone at once: the overlay closed some other way */
int arkshow_on(void);      /* 1: showing, also while it opens and closes */
/* On the window's thread, often. 1 once: it has closed (then *send says what was asked for). */
int arkshow_tick(uint32_t *send);

enum { ARKSHOW_LEFT, ARKSHOW_RIGHT, ARKSHOW_UP, ARKSHOW_DOWN };
void arkshow_move(int way);        /* to another Ark on the page; over its edge: the next page */
void arkshow_turn(int by);         /* so many spreads on or back */
void arkshow_tab(int tab);         /* to a tab's first spread (ARKTAB_*) */
void arkshow_pick(int place);      /* the spread's Ark number `place` */
int arkshow_hurry(void);           /* 1: something was moving and is now where it was going */

typedef struct {
    ArkSpread spread;
    int number, spreads;  /* this spread's, how many there are */
    int place;            /* the picked Ark's in it */
    int still;            /* 1: open, nothing moves */
    int tabs;             /* 1: the tabs are out */
    ArkLine line;         /* the picked Ark */
} ArkshowState;
int arkshow_state(ArkshowState *s);  /* 0: not on */
uint32_t arkshow_changes(void);      /* when to draw the overlay's own part again: the tabs, the key hints, the mouse's list */
int arkshow_tab_picture(const UiCanvas *c, int tab, float x, float y, float size);  /* 0: not loaded yet */

/* Where the book's 1600 x 675 design lies in a picture of w x h: pixels a unit, and its corner (book3d.c's own rule). */
void arkshow_fit(float w, float h, float *s, float *x, float *y);

/* In the present: new pictures into cmd, outside a rendering (arkshow_upload), then the book into one (arkshow_draw). */
void arkshow_upload(VkCommandBuffer cmd, uint32_t w, uint32_t h);
/* Each present without the book, when no earlier frame is still being drawn: 20 s after it closed its memory is given back. */
void arkshow_rest(void);
void arkshow_draw(VkCommandBuffer cmd, VkFormat format, int32_t x, int32_t y, uint32_t w, uint32_t h);
#endif
