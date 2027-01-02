/* The Ark Book in the game (docs/decisions/0096-ark-book.md): what is open, what moves, and its pages' pictures. arkshow.c
 *
 * Three threads meet here: the window's (keys, the mouse, arkshow_tick), the present's (arkshow_draw) and a painter of its
 * own, which draws the open spread's pages sharp for the window and with what was used, while the made ones show. */
#ifndef YW4_ARKSHOW_H
#define YW4_ARKSHOW_H
#include <stdint.h>

#include "arkbook.h"
#include "vk.h"

void arkshow_at_once(void);         /* the next arkshow_open shows it lying open, as soon as its pages are on the card */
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
void arkshow_next_tab(int by);     /* the first page of the tab after (1) or before (-1) the open one, if there is one */
void arkshow_pick(int place);      /* the spread's Ark number `place` */
/* The index at the back of the book. Opening it, the pages turn to it; arkshow_search(0) turns back to where it was opened. */
void arkshow_search(int on);
void arkshow_text(const char *text, int cursor, int typing);  /* what the search field holds (gamemenu.c has the field) */
/* On the index arkshow_move goes from one spot to the next (arkbook_spots). arkshow_press does what the chosen one says; what is
 * left to the caller: */
enum { ARKPRESS_DONE, ARKPRESS_TYPE, ARKPRESS_TEXT, ARKPRESS_USE };  /* typing; the text becomes `text`; the picked Ark */
int arkshow_press(char text[ARKFIND_TEXT]);
void arkshow_hover(int spot);      /* the mouse is on it (-1: on none): a tag there is the one Delete takes; nothing shows it */
void arkshow_back(int back);       /* the typing cursor goes in front of that many tags (ArkIndex.back) */
void arkshow_untag(int i);         /* takes the i-th tag out of the search; -1: the one under the mouse, or the chosen one, or the last */
int arkshow_caret(float x);        /* the byte of the search's text at x of the left page */
int arkshow_point(int spot);       /* the spot's number in ArkshowState.spot is chosen; 0: it isn't there any more */
void arkshow_pad(int pad);         /* whose button the search's shows (ArkBook.pad) */
void arkshow_note(int on);         /* the filters' note: 1 out, 0 away, -1 the other one */
void arkshow_scroll(int rows);
int arkshow_favourite(void);       /* the picked Ark: one more favourite, or no longer. 1: it is one now, -1: none is picked */
int arkshow_hurry(void);           /* 1: something was moving and is now where it was going */

typedef struct {
    ArkSpread spread;
    int number, spreads;  /* this spread's, how many there are */
    int place;            /* the picked Ark's in it */
    int still;            /* 1: open, nothing moves */
    int tabs;             /* 1: the tabs are out */
    int any;              /* 1: an Ark is picked */
    ArkLine line;         /* it */
    int fav;              /* it is a favourite */
    float heart[4];       /* where its heart is on the right page */
    float button[4];      /* and the search's button */
    int search;           /* 1: this is the index */
    int empty, note, typing, on_place, on_field, on_tag, over_tag, ntags, back;  /* there: nothing is looked for; the note is out; the field is being typed in; a result, the field, a tag is chosen; the mouse is on a tag; how many tags; ArkIndex.back */
    ArkSpot spot[ARKBOOK_SPOTS];
    int nspots;
} ArkshowState;
int arkshow_state(ArkshowState *s);  /* 0: not on */
uint32_t arkshow_changes(void);      /* when to draw the overlay's own part again: the key hints, the mouse's list */

/* Where the book's 1600 x 675 design lies in a picture of w x h: pixels a unit, and its corner (book3d.c's own rule). */
void arkshow_fit(float w, float h, float *s, float *x, float *y);

/* In the present: new pictures into cmd, outside a rendering (arkshow_upload), then the book into one (arkshow_draw). */
void arkshow_upload(VkCommandBuffer cmd, uint32_t w, uint32_t h);
/* Each present without the book, when no earlier frame is still being drawn: 20 s after it closed its memory is given back. */
void arkshow_rest(void);
void arkshow_draw(VkCommandBuffer cmd, VkFormat format, int32_t x, int32_t y, uint32_t w, uint32_t h);
#endif
