/* The Arks from the game's files instead of its memory: the same list (arks.h), and their pictures. arkfiles.c
 *
 * For the Ark Book (docs/decisions/0096-ark-book.md): its pages are made right after the build, when no game is running,
 * from the player's own files with their mods laid over them (romfs.h). Nothing of the game is in the repo. */
#ifndef YW4_ARKFILES_H
#define YW4_ARKFILES_H
#include <stdint.h>

/* Reads the tables and fills arks.c's list as arks_read does, none of them used. romfs_open first. Returns how many Arks. */
int arkfiles_read(void);
/* Only what the pictures need: the game's own list (arks_read) stays. */
void arkfiles_open(void);

enum { ARKPIC_YOKAI, ARKPIC_ITEM, ARKPIC_TRIBE, ARKPIC_RANK, ARKPIC_SOUL, ARKPIC_KEY };
enum { ARKKEY_GOLD, ARKKEY_PURPLE, ARKKEY_RED, ARKKEY_WHITE, ARKKEY_BLUE };  /* the blank Arks' colours, ARKPIC_KEY */
/* A picture, straight RGBA, cut to what isn't empty; kept until arkfiles_done. id: the Yo-kai's, the item's, a tribe 1..6,
 * a rank 1..6. ARKPIC_KEY: id is the colour, with the item `in` in its window (0: a star). NULL: there is none. */
typedef struct { const uint8_t *px; int w, h; } ArkPicture;
ArkPicture arkfiles_picture(int kind, uint32_t id, uint32_t in);
void arkfiles_done(void);  /* gives the memory back */
#endif
