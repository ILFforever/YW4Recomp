/* The Arks Ark Scan knows, for the overlay's Virtual Ark page (nfc.h sends the chosen one). arks.c
 *
 * Nothing of the game is kept here or in the repo: the list is the game's own table, read from its memory on the
 * game's thread when Ark Scan starts waiting (arks_read), and the names come from its own text, so a translation
 * mod's names show too. The page's search, filters and order work on that copy (arks_lines), from any thread. */
#ifndef YW4_ARKS_H
#define YW4_ARKS_H

#include <stddef.h>
#include <stdint.h>

enum { ARKS_MAX = 1024, ARK_NAME_MAX = 64, ARK_TRIBE_MAX = 32, ARK_GIVES_MAX = 320 };
enum { ARK_TRIBES = 6, ARK_RANKS = 6 };  /* numbered from 1 */
enum { ARK_PRIZES_MAX = 24, ARK_PRIZE_NAME = 48 };
/* Something an Ark gives: the chance that one Ark gives at least one of it. ID 0: its Yo-kai's soul, without a name. */
typedef struct {
    uint32_t id;
    float chance;  /* 0..1; 1: always */
    char name[ARK_PRIZE_NAME];
} ArkPrize;
/* What an Ark is named after: its Yo-kai, its own item, its tribe's Ark, or only two items it may give */
enum { ARK_YOKAI, ARK_PRIZE, ARK_TRIBE, ARK_ITEMS };

typedef struct {
    uint32_t number;            /* what the toy's tag says; nfc_ark_send */
    uint8_t kind;               /* ARK_* */
    uint8_t tribe;              /* 1..ARK_TRIBES, 0: none (or one the filters don't have) */
    uint8_t rank;               /* the Yo-kai's, 1 (lowest)..ARK_RANKS; 0: not a Yo-kai's Ark */
    uint8_t daily;              /* 1: once a day; 0: once */
    uint8_t used;               /* the game's own list has it: it would say so and give nothing */
    char name[ARK_NAME_MAX];    /* UTF-8 */
    uint8_t soul;               /* 1: it always gives its Yo-kai's soul */
    char first_time[ARK_NAME_MAX]; /* an item it gives once in a save, the first time ("": none) */
    char always[ARK_GIVES_MAX]; /* the items it always gives, ", " between */
    char gives[ARK_GIVES_MAX];  /* the ones it may give, its special one first; what didn't fit is left out */
    uint32_t yokai, own;        /* its Yo-kai's ID, the ID of the item it is named after (0: none): for its picture */
    int nprizes;
    ArkPrize prize[ARK_PRIZES_MAX];  /* the likeliest first */
} Ark;

/* Every tag has an ID of its own, which the game keeps once it is used. A virtual Ark's is made from its number, always
 * the same, so the game's own limits (once, once a day) hold as if the player owned one toy of each. Not one
 * the toys have: theirs start with their chip maker's number, 0x04. 7 bytes, and a zero. */
void ark_uid(uint32_t number, uint8_t uid[8]);

/* How arks_read asks for names; the real ones call the game (nfc.c), the tests' are made up. NULL or "": no name. */
typedef struct {
    void *ctx;
    const char *(*yokai)(void *ctx, uint32_t id);  /* a Yo-kai's name */
    const char *(*item)(void *ctx, uint32_t id);   /* an item's */
} ArkNames;

/* Copies the game's table. config, yokai and used are the game's objects (arks.c says what is read of them); on the
 * game's thread, while it holds them loaded. Returns how many Arks there are now. */
int arks_read(const void *config, const void *yokai, const void *used, const ArkNames *names);
int arks_count(void);          /* 0: not read yet */
/* A cheat (cheats.h): the Arks that work once, and the daily ones, are never used up: arks_lines says none is. */
void arks_unlimited(int once, int daily);
uint32_t arks_changes(void);   /* changes each time the list was read again */

/* One line of the page: Arks that differ only in their number show as one */
typedef struct {
    Ark ark;    /* the one to send: the first not used, else the first */
    int count;  /* how many there are */
    int left;   /* how many aren't used */
    uint32_t first;  /* the lowest number of them, used or not: the book's order */
} ArkLine;

enum { ARK_SORT_NAME, ARK_SORT_TRIBE, ARK_SORT_RANK, ARK_SORTS };
enum { ARK_LIMIT_ANY, ARK_LIMIT_ONCE, ARK_LIMIT_DAILY, ARK_LIMITS };
typedef struct {
    const char *search;  /* UTF-8; every word must be in the name, the tribe's or an item it gives. NULL, "": all */
    int tribe;           /* 0: any */
    int rank;            /* 0: any */
    int limit;           /* ARK_LIMIT_* */
    int hide_used;       /* leaves out lines with none left */
    int sort;            /* ARK_SORT_* */
} ArkQuery;

/* The lines that match, in order, from line `first` on: at most max are copied. Returns how many match in all. */
int arks_lines(const ArkQuery *q, int first, ArkLine *out, int max);

/* s as the search compares it: small letters, without accents. size: of out. */
void arks_fold(char *out, size_t size, const char *s);

/* A tribe's name, from the Ark it gives without the end all six share ("" until read). out: ARK_TRIBE_MAX bytes. */
void arks_tribe_name(int tribe, char *out);

#endif
