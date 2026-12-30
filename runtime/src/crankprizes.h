/* The "Post-game prizes" cheat (decision 0074): the Crank-a-kai gives the prizes it keeps for after the main story
 * from the start. The game's prize table is changed in memory at start, from the player's own copy (romfs.c). */
#ifndef YW4_CRANKPRIZES_H
#define YW4_CRANKPRIZES_H

#include <stddef.h>
#include <stdint.h>

#define CRANKPRIZES_TABLE "data/common/gamedata/capsule/capsule_config.cfg.bin"

/* 1 with YW4_CHEAT_PRIZES=1, unless YW4_CHEATS=0 turns every cheat off (cheats.h). */
int crankprizes_enabled(void);

/* Takes the prize table (the game's, or a mod's copy) and returns it with no prize waiting for the end of the story
 * (malloc'd, the same size), or NULL when none does or it isn't a table this reads. */
uint8_t *crankprizes_unlock(const uint8_t *b, size_t n, size_t *out_n);

#endif
