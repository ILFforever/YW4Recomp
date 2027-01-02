/* Pictures packed to BC7, a byte a pixel instead of four; the graphics card reads it as it is. bc7.c
 * Only mode 6 is made: one line of 16 colours, alpha included, a block. Enough for the Ark Book's pages (decision 0096). */
#ifndef YW4_BC7_H
#define YW4_BC7_H
#include <stddef.h>
#include <stdint.h>

static inline size_t bc7_size(uint32_t w, uint32_t h) { return (size_t)((w + 3) / 4) * ((h + 3) / 4) * 16; }
void bc7_pack(const uint8_t *rgba, uint32_t w, uint32_t h, uint8_t *out);  /* out: bc7_size bytes */

/* A picture with its smaller copies, each half the one before, largest first */
typedef struct {
    uint8_t *data;
    uint32_t w, h, levels;
} Bc7Picture;
size_t bc7_picture_size(uint32_t w, uint32_t h, uint32_t levels);
/* Packs rgba and its copies, which are made in rgba itself. data: malloc'd, NULL without memory. */
Bc7Picture bc7_picture(uint8_t *rgba, uint32_t w, uint32_t h);
#endif
