/* The Ark Book's contents and its pages' drawing (docs/decisions/0096-ark-book.md). arkbook.c
 *
 * The pages are made right after the build (`yw4 --make-ark-book`, recomp.build) from the player's own files, into
 * <work_dir>/arkbook/pages.bin: opening the book only loads them. Measures are the design's (book3d.h). */
#ifndef YW4_ARKBOOK_H
#define YW4_ARKBOOK_H
#include "arks.h"
#include "ui.h"

enum { ARKBOOK_ENTRIES = 256, ARKBOOK_SPREADS = 16, ARKBOOK_PER_PAGE = 20 };
enum { ARKTAB_FAVOURITES, ARKTAB_TRIBE, ARKTAB_SPECIAL = ARKTAB_TRIBE + 6, ARKTAB_GENERAL, ARKTAB_SEARCH };  /* ARKTAB_TRIBE + t - 1 */
enum { ARKTIER_NONE, ARKTIER_SURE, ARKTIER_ARKS, ARKTIER_HIGH, ARKTIER_PLAIN };  /* the general Arks, best first */

typedef struct {
    ArkLine line;
    uint8_t tier;  /* ARKTIER_*, for a general Ark */
    uint32_t top;  /* the prize its page puts first: always given and rare, else the rarest it may give */
} ArkEntry;
typedef struct {
    int tab, part, parts;  /* part 1..parts of its tab */
    int first, n;          /* its entries */
} ArkSpread;
typedef struct {
    ArkEntry entry[ARKBOOK_ENTRIES];
    int nentries;
    ArkSpread spread[ARKBOOK_SPREADS];
    int nspreads;
} ArkBook;

void arkbook_fill(ArkBook *b);  /* from the list arks.h has */
enum { ARKBOOK_PAGE_W = 622, ARKBOOK_PAGE_H = 576, ARKBOOK_COVER_W = 638, ARKBOOK_COVER_H = 604 };
/* The pages with (0, 0) at their corner. sel: the entry in the page that is picked, -1: none. */
void arkbook_draw_left(const UiCanvas *c, const ArkBook *b, int spread, int sel);
void arkbook_draw_right(const UiCanvas *c, const ArkBook *b, int entry);  /* entry -1: an empty page */
void arkbook_draw_cover(const UiCanvas *c);
void arkbook_draw_lining(const UiCanvas *c);
void arkbook_draw_board(const UiCanvas *c);  /* the back cover's inside with the sheets' edges on it */

enum { ARKBOOK_MAGIC = 0x424b5241, ARKBOOK_FORMAT = 3 };  /* "ARKB": pages.bin's head, then how many pictures, spreads, and arkbook_print;
 * each picture: its number (book3d.h), w, h, levels, then the levels (bc7.h) */
uint32_t arkbook_print(const ArkBook *b);  /* of the names and prizes in it: made pages with another one are of other mods */
void arkbook_place(int cols, int i, float r[4]);  /* where the i-th Ark of a left page is: x, y, w, h */
void arkbook_draw_tab(const UiCanvas *c, int tab, float x, float y, float size);

/* Draws every page into the file out, as if no Ark was used; `between` (NULL: none) is called after each. 0: done. */
int arkbook_save(const ArkBook *b, const char *out, void (*between)(void));
int arkbook_make(const char *romfs, const char *out);  /* yw4 --make-ark-book; 0: done */
#endif
