/* The Crank-a-kai's post-game prizes from the start (see crankprizes.h).
 *
 * The prize table is a Level-5 cfg.bin (the format: modmerge.c). Each prize a machine can give is an entry
 * CPSL_PRIZE_TABLE_INFO_DATA with five values: prize id, weight, two more, and the condition it waits for, a string,
 * or the int 0 for none. The conditions are the game's own expressions in base64. 129 of the 1,237 entries in 2.2.0
 * have the one below; chapters and side quests have others, which stay. */
#include <stdlib.h>
#include <string.h>

#include "crankprizes.h"

#define PRIZE_ENTRY 0xd3c9979cu  /* crc32("CPSL_PRIZE_TABLE_INFO_DATA") */
enum { CONDITION = 4, PRIZE_VALUES = 5 };
enum { TYPE_STRING = 0, TYPE_INT = 1 };

/* GetGlobalBitFlag(0x2cb86a25) == 1: the flag chapter 10's script sets after the final scenes. */
static const char STORY_FINISHED[] = "AAAAABgFNSo9RUMACgEoAAYCNCy4aiUyAAAAAXg=";

int crankprizes_enabled(void) {
    const char *on = getenv("YW4_CHEAT_PRIZES"), *cheats = getenv("YW4_CHEATS");
    return on && *on && *on != '0' && !(cheats && !strcmp(cheats, "0"));
}

static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

uint8_t *crankprizes_unlock(const uint8_t *b, size_t n, size_t *out_n) {
    if (n < 16) return NULL;
    uint32_t count = get32(b), st = get32(b + 4), sl = get32(b + 8);
    if (st > n || sl > n - st) return NULL;
    uint8_t *o = malloc(n);
    if (!o) return NULL;
    memcpy(o, b, n);
    int unlocked = 0;
    size_t p = 16;
    for (uint32_t i = 0; i < count; i++) {
        if (p + 5 > st) goto bad;
        uint32_t crc = get32(b + p);
        unsigned k = b[p + 4];
        size_t types = p + 5, vals = (types + (k + 3) / 4 + 3) & ~(size_t)3;
        p = vals + 4 * (size_t)k;
        if (p > st) goto bad;
        if (crc != PRIZE_ENTRY || k != PRIZE_VALUES) continue;
        size_t type = types + CONDITION / 4, val = vals + 4 * CONDITION;  /* its type: the low two bits */
        uint32_t s = get32(b + val);
        if ((b[type] & 3) != TYPE_STRING || s >= sl || sl - s < sizeof STORY_FINISHED ||
            memcmp(b + st + s, STORY_FINISHED, sizeof STORY_FINISHED))
            continue;
        o[type] |= TYPE_INT;  /* the int 0: how the table writes "no condition" */
        memset(o + val, 0, 4);
        unlocked++;
    }
    if (!unlocked) goto bad;
    *out_n = n;
    return o;
bad:
    free(o);
    return NULL;
}
