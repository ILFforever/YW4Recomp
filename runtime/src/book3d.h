/* The Ark Book as a 3D object, drawn by the graphics card (docs/decisions/0096-ark-book.md).
 *
 * The page drawings are pictures on the card, made once; every frame only the sheets in the air are bent again: a few
 * hundred points each, worked out here and lit smoothly by the direction the paper faces. Nothing is drawn by the CPU
 * and nothing is copied while the book moves.
 *
 * Measures are the design's: a 1600 x 675 page (Ark Book mock-up), its spine at x 834. book3d_draw fits it to any size. */
#ifndef YW4_BOOK3D_H
#define YW4_BOOK3D_H
#include "bc7.h"
#include "vk.h"

enum { BOOK_SPREADS = 24 };                     /* at most this many pairs of pages */
enum { BOOK_COVER = 2 * BOOK_SPREADS, BOOK_LINING, BOOK_BOARD, BOOK_BLANK, BOOK_TABS, BOOK_TEX };
/* picture numbers: 2 * s the left page of the spread with the pictures s (BookPose.slot), 2 * s + 1 its right page; then the closed book's front, the inside of
 * the cover, the open covers under the pages, an empty page, and the tabs at the book's left: a row a tab, as it is and as it is chosen */
enum { BOOK_NTABS = 9, BOOK_TAB_W = 184, BOOK_TAB_H = 57 };  /* a tab's part of that picture, units */

typedef struct {
    uint8_t slot[BOOK_SPREADS];  /* which pictures the i-th spread from the front has */
    int from, to;     /* the spread shown, and the one the pages turn to (the same: nothing turns) */
    float turn;       /* ms since the turn began (book3d_turn_ms: done) */
    float open;       /* 0 closed .. 1 open */
    float gone;       /* 0 shown .. 1 faded away */
    int tab, tab_was; /* the chosen tab, and the one before this turn; -1: none */
    float ring[4];    /* a ring on the left page's side: x, y, w, h from its corner; w 0: none */
} BookPose;

/* Puts a picture (premultiplied) on the card as picture `n`, its smaller copies for when it is seen at an angle; the one that
 * was there goes. Records into cmd, outside a rendering, when no earlier frame is still being drawn. */
int book3d_picture(VkCommandBuffer cmd, int n, const Bc7Picture *p);
/* All of them off the card again; also when no earlier frame is still being drawn. Returns how many bytes they took there. */
size_t book3d_release(void);
float book3d_turn_ms(int from, int to);
/* Draws into an open rendering of `format`, into its part at (x, y) of w x h pixels, blended over what is there. frame: counts up,
 * a frame still in flight keeps its points. Returns the number of points used, -1 on an error. */
int book3d_draw(VkCommandBuffer cmd, VkFormat format, int32_t x, int32_t y, uint32_t w, uint32_t h, const BookPose *pose, int frame);
/* 1 while the last drawn picture had something in the air (the frame rate isn't held at 30 then, framerate.c). Any thread. */
int book3d_moving(void);
#endif
