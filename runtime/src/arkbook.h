/* The Ark Book's contents and its pages' drawing (docs/decisions/0096-ark-book.md). arkbook.c
 *
 * The pages are made right after the build (`yw4 --make-ark-book`, recomp.build) from the player's own files, into
 * <work_dir>/arkbook/pages.bin: opening the book only loads them. Measures are the design's (book3d.h). */
#ifndef YW4_ARKBOOK_H
#define YW4_ARKBOOK_H
#include "arksearch.h"
#include "ui.h"

enum { ARKBOOK_SPREADS = 24, ARKBOOK_PER_PAGE = 20, ARKBOOK_ROWS = 4 };  /* rows of a page of results: 4 each */
enum { ARKTAB_FAVOURITES, ARKTAB_TRIBE, ARKTAB_SPECIAL = ARKTAB_TRIBE + 6, ARKTAB_GENERAL, ARKTAB_SEARCH };  /* ARKTAB_TRIBE + t - 1 */
enum { ARKTIER_NONE, ARKTIER_SURE, ARKTIER_ARKS, ARKTIER_HIGH, ARKTIER_PLAIN };  /* the general Arks, best first */

typedef struct {
    int tab, part, parts;  /* part 1..parts of its tab */
    int first, n;          /* its places: entries from `first` on; on Favourites in fav[], on Search in index.found.at[] */
    int slot;              /* its pictures' number (book3d.h): the same however many favourites come before it */
} ArkSpread;
/* The index at the back: what is looked for, what was found, and how its page looks */
typedef struct {
    ArkFind find;
    ArkFound found;
    int cursor, typing;    /* in the text, bytes; 1: it is being typed */
    int back;              /* typed in: how many tags the cursor is in front of (0: it is in the text) */
    int note;              /* 1: the filters lie on the page */
    int row;               /* the first row of results shown */
} ArkIndex;
typedef struct {
    ArkEntry entry[ARKBOOK_ENTRIES];
    int nentries;
    ArkSpread spread[ARKBOOK_SPREADS];  /* Favourites, the Arks' own (always the same), Search */
    int nspreads, nown;    /* how many of them are the Arks' own: the ones made by the build, slots 0 to nown - 1 */
    int fav[ARKBOOK_ENTRIES], nfav;     /* the favourites' entries */
    ArkIndex index;
    int pad;               /* whose button that one shows: 0 the keyboard's, 1 a controller's, 2 a PlayStation one's */
} ArkBook;
enum { ARKBOOK_SEARCH_SLOT = ARKBOOK_SPREADS - 1 };
void arkbook_fill(ArkBook *b);     /* from the list arks.h has; the index stays as it was */
void arkbook_arrange(ArkBook *b);  /* the favourites were changed (ArkEntry.fav) */
void arkbook_find(ArkBook *b);     /* index.find was changed */
int arkbook_at(const ArkBook *b, int spread, int place);  /* the entry there, -1: none */
int arkbook_slot(const ArkBook *b, int slot);             /* the spread with these pictures, -1: none */

/* What can be chosen on the index's page (its corner at (0, 0)), by the mouse or by moving; with the note only what is on it */
enum { ARKSPOT_FIELD, ARKSPOT_CLEAR, ARKSPOT_TAG, ARKSPOT_FILTER, ARKSPOT_PRIZE, ARKSPOT_TRIBE, ARKSPOT_KIND, ARKSPOT_PLACE, ARKSPOT_OPTION };
enum { ARKBOOK_SPOTS = 48 };
enum { ARKOPT_KIND, ARKOPT_TRIBE, ARKOPT_RANK, ARKOPT_BY, ARKOPT_UNUSED, ARKOPT_FAVS };
typedef struct {
    float x, y, w, h;
    int kind;  /* ARKSPOT_* */
    int a;     /* TAG: an ARKOPT_*; PRIZE: the item's ID; TRIBE, KIND: which; PLACE: which result; OPTION: ARKOPT_* * 16 + its value */
} ArkSpot;
int arkbook_spots(const ArkBook *b, ArkSpot out[ARKBOOK_SPOTS]);
const char *arkbook_item(const ArkBook *b, uint32_t id);  /* a prize's name, "": no Ark gives it */
/* The heart next to the picked Ark's name on the right page: x, y, w, h */
void arkbook_heart(const ArkEntry *e, float r[4]);
enum { ARKBOOK_PAGE_W = 622, ARKBOOK_PAGE_H = 576, ARKBOOK_COVER_W = 638, ARKBOOK_COVER_H = 604 };
enum { ARKBOOK_USE_Y = 514 };  /* the Use button on a right page: 290, this, 312 x 48 */
/* The button to the index (on the index: back from it) at the top right of a right page: x, y, w, h */
void arkbook_button(const ArkBook *b, int index, float r[4]);
/* The pages with (0, 0) at their corner. place: which Ark of the spread is picked. */
void arkbook_draw_left(const UiCanvas *c, const ArkBook *b, int spread);
void arkbook_draw_right(const UiCanvas *c, const ArkBook *b, int spread, int place);  /* spread -1: an empty page */
void arkbook_draw_cover(const UiCanvas *c);
void arkbook_draw_lining(const UiCanvas *c);
void arkbook_draw_board(const UiCanvas *c);  /* the back cover's inside with the sheets' edges on it */

enum { ARKBOOK_MAGIC = 0x424b5241, ARKBOOK_FORMAT = 8 };  /* "ARKB": pages.bin's head, then how many pictures, spreads, and arkbook_print;
 * each picture: its number (book3d.h), w, h, levels, then the levels (bc7.h) */
uint32_t arkbook_print(const ArkBook *b);  /* of the names and prizes in it: made pages with another one are of other mods */
int arkbook_caret(const ArkBook *b, float x);  /* the byte of the search's text nearest to x of its page */
void arkbook_place(int cols, int i, float r[4]);  /* where the i-th Ark of a left page is: x, y, w, h */
void arkbook_draw_tab(const UiCanvas *c, int tab, float x, float y, float size);
void arkbook_draw_tabs(const UiCanvas *c);  /* the book's tabs, BOOK_TABS (book3d.h) */

/* Draws every page of the Arks' own into the file out, as if none was used or a favourite; `between` (NULL: none) is called after each. 0: done. */
int arkbook_save(const ArkBook *b, const char *out, void (*between)(void));
int arkbook_make(const char *romfs, const char *out);  /* yw4 --make-ark-book; 0: done */
#endif
