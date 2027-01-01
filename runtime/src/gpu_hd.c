/* Small pictures of the game's that we redrew larger (owner, 2027-01-01: the pedestrians' red man was a blur at 4K). The
 * texture is known by its shape and a fingerprint of its first level; gpu.c then makes the image with our picture, at our
 * size, in place of the game's. The same corner of the picture shows the same thing, so the models need no change.
 *
 * The pictures are our own drawings (tools/yw4/signal_create.py), built into the program; of the game's only the
 * fingerprint is here. Another one: a line in `pictures`. YW4_HD_PICTURES=0: the game's. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "gpu_internal.h"

#ifdef __clang__
#pragma clang diagnostic ignored "-Wc23-extensions"  /* #embed, as ui.c */
#endif
static const unsigned char signal_bc7[] = {
#embed "../assets/signal.bc7"
};

enum { BLOCK = 4, SMALL_MAX = 64 };  /* the largest of the game's looked at, in texels */

#define SIGNAL {512, 512, 8, signal_bc7, sizeof signal_bc7}

static const struct {
    uint32_t width, height;
    uint64_t print;  /* FNV-1a 64 of level 0's blocks, rows from the top */
    const char *name;
    HdPicture ours;
} pictures[] = {
    {32, 32, 0xbd247ca59b3b95d4ull, "signal lamps (BC7)", SIGNAL},  /* t101g_signal.1 */
    {32, 32, 0x83b7e72917d03769ull, "signal lamps (BC1)", SIGNAL},  /* the same, rougher: by the bridge to the shopping street */
};
_Static_assert(sizeof signal_bc7 == 349520, "signal.bc7: 512 x 512 BC7 and its levels down to 4 x 4");

const HdPicture *gpu_hd_picture(const NvnTexture *t) {
    const TexLayout *L = &t->layout;
    const VkFormat f = gpu_format(t->format);
    if (!(f == VK_FORMAT_BC7_UNORM_BLOCK || f == VK_FORMAT_BC7_SRGB_BLOCK ||
          (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK)) || L->width > SMALL_MAX || L->height > SMALL_MAX ||
        !t->addr || t->target != TARGET_2D || t->pool_flags & POOL_CPU_NO_ACCESS) return NULL;
    for (size_t i = 0; i < sizeof pictures / sizeof *pictures; i++) {
        if (pictures[i].width != L->width || pictures[i].height != L->height) continue;
        static int on = -1;
        if (on < 0) {
            const char *e = getenv("YW4_HD_PICTURES");
            on = !e || *e != '0';
        }
        if (!on) return NULL;
        uint8_t blocks[SMALL_MAX / BLOCK * (SMALL_MAX / BLOCK) * 16];
        const LevelLayout lv = tegra_level(L, 0);
        const size_t n = (size_t)lv.wb * lv.hb * L->fmt->bpb;
        if (n > sizeof blocks) continue;
        tegra_read_region(L, (const uint8_t *)(uintptr_t)t->addr, 0, 0, 0, 0, 0, lv.w, lv.h, lv.d, blocks);
        uint64_t h = 0xCBF29CE484222325ull;
        for (size_t k = 0; k < n; k++) h = (h ^ blocks[k]) * 0x100000001B3ull;
        if (h != pictures[i].print) continue;
        static int logged;
        if (logged++ < 4) fprintf(stderr, "yw4: gpu: %s at %#" PRIx64 ": our picture, %ux%u for %ux%u\n", pictures[i].name, t->addr,
                                  pictures[i].ours.width, pictures[i].ours.height, L->width, L->height);
        return &pictures[i].ours;
    }
    return NULL;
}

/* ours are BC7: in the colour space of the format the game's texture has */
VkFormat gpu_hd_format(VkFormat f) {
    return f == VK_FORMAT_BC7_SRGB_BLOCK || f == VK_FORMAT_BC1_RGB_SRGB_BLOCK || f == VK_FORMAT_BC1_RGBA_SRGB_BLOCK
               ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
}
