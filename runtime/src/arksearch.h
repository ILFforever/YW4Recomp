/* Finding Arks in the Ark Book: by what was typed and by what was picked. arksearch.c */
#ifndef YW4_ARKSEARCH_H
#define YW4_ARKSEARCH_H
#include "arks.h"

enum { ARKBOOK_ENTRIES = 256, ARKFIND_TEXT = 100 };
typedef struct {
    ArkLine line;
    uint8_t tier;  /* ARKTIER_*, for a general Ark */
    uint8_t fav;
    uint32_t top;  /* the prize its page puts first: always given and rare, else the rarest it may give */
} ArkEntry;

enum { ARKKIND_ALL, ARKKIND_YOKAI, ARKKIND_TRIBE, ARKKIND_SPECIAL, ARKKIND_GENERAL, ARKKINDS };
enum { ARKBY_MATCH, ARKBY_NAME, ARKBY_RANK, ARKBYS };
typedef struct {
    char text[ARKFIND_TEXT];  /* UTF-8 */
    int kind, tribe, rank;    /* 0: all; rank as in Ark */
    int unused, favs;         /* only those with one left; only favourites */
    int by;                   /* ARKBY_* */
} ArkFind;
typedef struct {
    int n;
    uint16_t at[ARKBOOK_ENTRIES];   /* the entries found, the best first */
    int8_t prize[ARKBOOK_ENTRIES];  /* for entry i: its prize that was searched for, -1: it was found another way */
    int prizes;                     /* how many were found by a prize */
} ArkFound;

int arkfind_empty(const ArkFind *f);  /* 1: nothing typed or picked (the order alone is nothing) */
int arkfind_kind(const ArkEntry *e);
/* Nothing typed or picked finds nothing. Typed text is looked for at the start of a name, then of a word in it, then of the
 * tribe's name, then of a prize's, the likeliest first. label(e): what else an Ark is called, "" or NULL for nothing. */
void arkfind_run(const ArkFind *f, const ArkEntry *e, int n, const char *(*label)(const ArkEntry *e), ArkFound *out);
#endif
