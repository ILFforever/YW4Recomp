/* The overlay's 2D drawing kit (ui.h). Shapes are drawn by coverage: each image pixel's centre measured against
 * the shape (a rounded box's signed distance), so edges are smooth at any scale. Text through stb_truetype (its
 * implementation is in hud.c), icons through nanosvg. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_truetype.h"
#include "ui.h"

#include "host.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
#pragma clang diagnostic ignored "-Wunused-function"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "../../third_party/nanosvg/nanosvg.h"
#include "../../third_party/nanosvg/nanosvgrast.h"

/* The fonts, built into the program (third_party/fonts/README.md) */
static const unsigned char font_r500[] = {
#embed "../../third_party/fonts/MPLUSRounded1c-Medium.ttf"
};
static const unsigned char font_r700[] = {
#embed "../../third_party/fonts/MPLUSRounded1c-Bold.ttf"
};
static const unsigned char font_r800[] = {
#embed "../../third_party/fonts/MPLUSRounded1c-ExtraBold.ttf"
};
static const unsigned char font_g400[] = {
#embed "../../third_party/fonts/ZenKakuGothicNew-Regular.ttf"
};
static const unsigned char font_g500[] = {
#embed "../../third_party/fonts/ZenKakuGothicNew-Medium.ttf"
};
static const unsigned char font_g700[] = {
#embed "../../third_party/fonts/ZenKakuGothicNew-Bold.ttf"
};
/* Chinese and Japanese letters: Noto Sans SC cut down (tools/yw4/cjkfont.py), the first fallback below */
static const unsigned char font_cjk[] = {
#embed "../../third_party/fonts/NotoSansSC-SemiBold-yw4.ttf"
};
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

static stbtt_fontinfo fonts[UI_FONTS];
static int fonts_state;  /* 0 not loaded, 1 loaded, -1 failed */
static HostLock load_lock = HOST_LOCK_INIT;

/* Letters the Latin fonts don't have: Japanese and Chinese in the game's prompts and names. A chain tried in
 * order for each letter: first the built-in CJK font (font_cjk: ~11,600 letters, the same on every PC), then the
 * system's fonts for the rare ones it leaves out (one system font rarely has them all: Yu Gothic has no
 * simplified-only Chinese like 给 or 个, DejaVu no CJK at all). Japanese first (the game's own language), then
 * simplified and traditional Chinese, then a general font. On Linux fontconfig names the fonts installed for each
 * language (a fixed path list missed distributions' layouts: issue #3), the fixed paths after it. Loaded on the
 * first letter that needs them. */
enum { UI_FALLBACK_FONT = UI_FONTS, FALLBACK_MAX = 8 };
static stbtt_fontinfo fallback_fonts[FALLBACK_MAX];
static int nfallback;
static int fallback_state;  /* 0 not tried, 1 at least one loaded, -1 none */
static char fallback_paths[FALLBACK_MAX][512];

static void fallback_add(const char *path, int index) {
    if (!path || !*path || nfallback >= FALLBACK_MAX) return;
    for (int k = 0; k < nfallback; k++)
        if (!strcmp(fallback_paths[k], path)) return;  /* fontconfig and the list can name the same file */
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = n > 0 ? malloc((size_t)n) : NULL;
    int ok = d && fread(d, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    int offset = ok ? stbtt_GetFontOffsetForIndex(d, index) : -1;
    if (offset < 0) offset = ok ? stbtt_GetFontOffsetForIndex(d, 0) : -1;
    /* stb_truetype reads TrueType and CFF outlines; a variable CFF2 font (some Noto CJK packages) fails here */
    if (offset >= 0 && stbtt_InitFont(&fallback_fonts[nfallback], d, offset)) {
        snprintf(fallback_paths[nfallback], sizeof fallback_paths[nfallback], "%s", path);
        fprintf(stderr, "yw4: ui: fallback font %d: %s (face %d)\n", nfallback, path, index);
        nfallback++;
        return;
    }
    free(d);
}

#ifndef _WIN32
/* fontconfig's best font for a language (`fc-match :lang=zh-cn`), its file and face index. */
static void fallback_fc(const char *lang) {
    char cmd[128], line[600];
    snprintf(cmd, sizeof cmd, "fc-match -f '%%{file}|%%{index}' ':lang=%s' 2>/dev/null", lang);
    FILE *p = popen(cmd, "r");
    if (!p) return;
    if (fgets(line, sizeof line, p)) {
        char *bar = strrchr(line, '|');
        int index = 0;
        if (bar) *bar = 0, index = atoi(bar + 1);
        fallback_add(line, index);
    }
    pclose(p);
}
#endif

/* The built-in CJK font: fallback 0. */
static int fallback_builtin(void) {  /* under load_lock, as all loading: the Ark Book's painter draws text too */
    if (fallback_state) return fallback_state > 0;
    fallback_state = -1;
    if (stbtt_InitFont(&fallback_fonts[0], font_cjk, stbtt_GetFontOffsetForIndex(font_cjk, 0))) {
        snprintf(fallback_paths[0], sizeof fallback_paths[0], "(built in)");
        nfallback = 1;
        fallback_state = 1;
    } else fprintf(stderr, "yw4: ui: built-in CJK font unreadable\n");
    return fallback_state > 0;
}

/* The system's fonts, after it: read (tens of MB) only when a letter isn't in the built-in one. */
static int system_state;  /* 0 not tried, 1 tried */

static void fallback_system(void) {
    if (system_state) return;
    system_state = 1;
    int before = nfallback;
#ifdef _WIN32
    static const char *const paths[] = {
        "C:/Windows/Fonts/YuGothM.ttc",  "C:/Windows/Fonts/meiryo.ttc", "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/msjh.ttc",     "C:/Windows/Fonts/msgothic.ttc", "C:/Windows/Fonts/simsun.ttc",
        "C:/Windows/Fonts/segoeui.ttf",
    };
#else
    fallback_fc("ja");
    fallback_fc("zh-cn");
    fallback_fc("zh-tw");
    static const char *const paths[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/adobe-source-han-sans/SourceHanSans.ttc",
        "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    };
#endif
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) fallback_add(paths[i], 0);
    if (nfallback == before) fprintf(stderr, "yw4: ui: no system font found for letters outside the built-in ones\n");
}

/* The first fallback font that has cp, or -1. */
static int fallback_for(int cp) {
    int found = -1;
    host_lock(&load_lock);
    fallback_builtin();
    for (int pass = 0; pass < 2 && found < 0; pass++) {
        for (int k = 0; k < nfallback && found < 0; k++)
            if (stbtt_FindGlyphIndex(&fallback_fonts[k], cp)) found = k;
        if (found >= 0 || system_state) break;
        fallback_system();
    }
    host_unlock(&load_lock);
    return found;
}

static int fonts_ready(void) {
    int state = __atomic_load_n(&fonts_state, __ATOMIC_ACQUIRE);
    if (state) return state > 0;
    host_lock(&load_lock);
    const unsigned char *data[UI_FONTS] = {font_r500, font_r700, font_r800, font_g400, font_g500, font_g700};
    state = 1;
    for (int i = 0; !fonts_state && i < UI_FONTS; i++)
        if (!stbtt_InitFont(&fonts[i], data[i], stbtt_GetFontOffsetForIndex(data[i], 0))) {
            fprintf(stderr, "yw4: ui: built-in font %d unreadable\n", i);
            state = -1;
        }
    if (!fonts_state) __atomic_store_n(&fonts_state, state, __ATOMIC_RELEASE);
    state = fonts_state;
    host_unlock(&load_lock);
    return state > 0;
}

/* ---- pixels */

static void blend(const UiCanvas *c, int x, int y, uint32_t rgb, float a) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    uint8_t *p = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
    const int src[3] = {(int)(rgb >> 16 & 255), (int)(rgb >> 8 & 255), (int)(rgb & 255)};
    /* "over", kept premultiplied: on an opaque picture the same as before (alpha stays 255); on a see-through one
     * (the HUD) the alpha builds up as layers are drawn */
    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((float)p[k] + ((float)src[k] - (float)p[k]) * a + 0.5f);
    p[3] = (uint8_t)(a * 255.0f + (float)p[3] * (1.0f - a) + 0.5f);
}

/* blend for the pixels x0 <= x < x1 of a row inside the picture, all with one colour and alpha: the same values. Nearly
 * every pixel of an overlay is in such a run (its tint covers the window), so an opaque one is stored, and a see-through
 * one looked up: what blend makes of each of the 256 values a channel can have, worked out once for the run's colour. */
typedef struct {
    uint32_t rgb;
    float a;
    int made;
    uint8_t of[4][256];
} Run;
static void blend_run(const UiCanvas *c, Run *t, int x0, int x1, int y, uint32_t rgb, float a) {
    if (x1 <= x0 || a <= 0.0f) return;
    uint8_t *p = c->px + ((size_t)y * (size_t)c->w + (size_t)x0) * 4, *end = p + (size_t)(x1 - x0) * 4;
    if (a >= 1.0f) {
        const uint8_t one[4] = {(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255};
        for (; p < end; p += 4) memcpy(p, one, 4);
        return;
    }
    if (!t->made && x1 - x0 < 64) {  /* too short for the table */
        for (int x = x0; x < x1; x++) blend(c, x, y, rgb, a);
        return;
    }
    if (!t->made || t->rgb != rgb || t->a != a) {
        uint8_t all[256 * 4];
        for (int v = 0; v < 256; v++) memset(all + v * 4, v, 4);
        const UiCanvas row = {all, 256, 1, 1, 0, 0};
        for (int v = 0; v < 256; v++) {
            blend(&row, v, 0, rgb, a);
            for (int k = 0; k < 4; k++) t->of[k][v] = all[v * 4 + k];
        }
        t->rgb = rgb, t->a = a, t->made = 1;
    }
    for (; p < end; p += 4) p[0] = t->of[0][p[0]], p[1] = t->of[1][p[1]], p[2] = t->of[2][p[2]], p[3] = t->of[3][p[3]];
}
/* the pixels of x0 <= i < x1 whose middle (i + 0.5) is from lo to hi, as *a <= i < *b */
static void run_of(float lo, float hi, int x0, int x1, int *a, int *b) {
    *a = *b = x0;
    if (!(lo <= hi)) return;
    int i = (int)ceilf(lo - 0.5f), e = (int)floorf(hi - 0.5f) + 1;
    *a = i < x0 ? x0 : i > x1 ? x1 : i, *b = e > x1 ? x1 : e < *a ? *a : e;
}

/* the signed distance from (px, py) to a rounded box (image pixels), negative inside */
static float box_dist(float px, float py, float x0, float y0, float x1, float y1, float r) {
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    float hx = (x1 - x0) * 0.5f - r, hy = (y1 - y0) * 0.5f - r;
    float qx = fabsf(px - cx) - hx, qy = fabsf(py - cy) - hy;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static float cover(float d) { return d <= -0.5f ? 1.0f : d >= 0.5f ? 0.0f : 0.5f - d; }

static void box_a(const UiCanvas *c, float x, float y, float w, float h, float r, uint32_t fill, float fa, float bw,
                  uint32_t border, float ba);

void ui_rect(const UiCanvas *c, float x, float y, float w, float h, uint32_t rgb, float a) {
    box_a(c, x, y, w, h, 0, rgb, a, 0, 0, 1);
}

static void box_a(const UiCanvas *c, float x, float y, float w, float h, float r, uint32_t fill, float fa, float bw,
                  uint32_t border, float ba) {
    float s = c->s;
    float x0 = c->ox + x * s, y0 = c->oy + y * s, x1 = x0 + w * s, y1 = y0 + h * s, R = r * s, B = bw * s;
    if (B > 0 && border == fill && ba == fa) B = 0;  /* same colour and alpha: one fill, no inner seam */
    float mr = (x1 - x0 < y1 - y0 ? x1 - x0 : y1 - y0) * 0.5f;
    if (R > mr) R = mr;
    float iR = R - B > 0 ? R - B : 0;
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > c->w) ix1 = c->w;
    if (iy1 > c->h) iy1 = c->h;
    /* the solid inside: where the fill alone shows, fully (the box, or with a border the box inside it), away from
     * the rounded corners, at least half a pixel in from every edge. There the distance is the plain box's and
     * covers the pixel: no distance needed (two square roots a pixel with a border). The same pixels as before. */
    int inner = B <= 0 || (x1 - x0 > 2 * B && y1 - y0 > 2 * B);
    float sx0 = B > 0 ? x0 + B : x0, sy0 = B > 0 ? y0 + B : y0, sx1 = B > 0 ? x1 - B : x1, sy1 = B > 0 ? y1 - B : y1;
    float sR = B > 0 ? iR : R;
    Run solid;
    solid.made = 0;
    for (int j = iy0; j < iy1; j++) {
        float py = (float)j + 0.5f, lo = 1, hi = 0;
        if (inner && py - sy0 >= 0.5f && sy1 - py >= 0.5f) {
            int straight = py >= sy0 + sR && py <= sy1 - sR;
            lo = straight || sR < 0.5f ? sx0 + 0.5f : sx0 + sR;
            hi = straight || sR < 0.5f ? sx1 - 0.5f : sx1 - sR;
        }
        int from, to;
        run_of(lo, hi, ix0, ix1, &from, &to);
        blend_run(c, &solid, from, to, j, fill, fa);
        for (int i = ix0; i < ix1; i++) {
            if (i == from && (i = to) >= ix1) break;
            float px = (float)i + 0.5f;
            float co = cover(box_dist(px, py, x0, y0, x1, y1, R));
            if (co <= 0) continue;
            if (B <= 0) {
                blend(c, i, j, fill, co * fa);
                continue;
            }
            float ci = x1 - x0 > 2 * B && y1 - y0 > 2 * B ? cover(box_dist(px, py, x0 + B, y0 + B, x1 - B, y1 - B, iR)) : 0;
            /* the border where the inner box isn't, the fill inside it: one combined blend so the background doesn't
             * leak through the 1 px antialiased seam between them */
            if (ci <= 0.0f) {
                blend(c, i, j, border, co * ba);
            } else if (ci >= 1.0f) {
                blend(c, i, j, fill, co * fa);
            } else {
                float ab = co * (1.0f - ci) * ba, af = co * ci * fa, a = ab + af;
                if (a > 0.0f) {
                    uint32_t r8 = (uint32_t)(((border >> 16 & 255) * ab + (fill >> 16 & 255) * af) / a + 0.5f);
                    uint32_t g8 = (uint32_t)(((border >> 8 & 255) * ab + (fill >> 8 & 255) * af) / a + 0.5f);
                    uint32_t b8 = (uint32_t)(((border & 255) * ab + (fill & 255) * af) / a + 0.5f);
                    blend(c, i, j, r8 << 16 | g8 << 8 | b8, a);
                }
            }
        }
    }
}

void ui_box(const UiCanvas *c, float x, float y, float w, float h, float r, uint32_t fill, float bw, uint32_t border) {
    box_a(c, x, y, w, h, r, fill, 1.0f, bw, border, 1.0f);
}

void ui_card(const UiCanvas *c, float x, float y, float w, float h, float r, uint32_t fill, float fa, float bw,
             uint32_t border, float ba) {
    box_a(c, x, y, w, h, r, fill, fa, bw, border, ba);
}

void ui_box_alpha(const UiCanvas *c, float x, float y, float w, float h, float r, uint32_t rgb, float a) {
    box_a(c, x, y, w, h, r, rgb, a, 0, 0, 1);
}

void ui_shadow(const UiCanvas *c, float x, float y, float w, float h, float r, float blur, uint32_t rgb, float a) {
    enum { STEPS = 12 };  /* layers from the widest to the box itself: a soft edge like CSS box-shadow */
    /* The layers are the box grown by e with its corners' radius grown by e too, so a pixel's distance to layer i
     * is its distance to the box minus e_i: one distance a pixel (one square root) gives all twelve, and their
     * "over"s of one colour are one blend with the combined alpha. Inside the box's straight parts every layer
     * covers the pixel: a constant, no distance at all. As twelve box_a calls this was most of a popup's redraw
     * (12 passes over the whole box, each pixel's distance with a square root: 230 ms for the 4K Diary page,
     * owner 2026-11-17). Where the radius would be clamped (a box smaller than its corners) the grown boxes are
     * not offsets of it: the layers are drawn one by one there, as before. */
    float s = c->s, bx0 = c->ox + x * s, by0 = c->oy + y * s, bx1 = bx0 + w * s, by1 = by0 + h * s, R = r * s;
    float la = a / STEPS * 1.6f;
    if (la > 1.0f) la = 1.0f;
    if (blur > 0 && la > 0 && w > 0 && h > 0 && R <= (bx1 - bx0 < by1 - by0 ? bx1 - bx0 : by1 - by0) * 0.5f) {
        float E[STEPS], emax = blur * 0.5f * s;
        for (int i = 0; i < STEPS; i++) E[i] = emax * (float)(i + 1) / STEPS;
        float full = 1.0f;  /* what is left of the picture under all twelve */
        for (int i = 0; i < STEPS; i++) full *= 1.0f - la;
        int ix0 = (int)floorf(bx0 - emax), iy0 = (int)floorf(by0 - emax), ix1 = (int)ceilf(bx1 + emax),
            iy1 = (int)ceilf(by1 + emax);
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (ix1 > c->w) ix1 = c->w;
        if (iy1 > c->h) iy1 = c->h;
        Run solid;
        solid.made = 0;
        for (int j = iy0; j < iy1; j++) {
            float py = (float)j + 0.5f;
            /* the row's part inside the box away from its corners: distance <= 0 there, inside every layer
             * (the smallest grows the box by E[0]: covered when distance - E[0] <= -0.5) */
            float lo = 1, hi = 0;
            if (E[0] >= 0.5f && py >= by0 && py <= by1) {
                if (py >= by0 + R && py <= by1 - R) lo = bx0, hi = bx1;
                else lo = bx0 + R, hi = bx1 - R;
            }
            int from, to;
            run_of(lo, hi, ix0, ix1, &from, &to);
            blend_run(c, &solid, from, to, j, rgb, 1.0f - full);
            for (int i = ix0; i < ix1; i++) {
                if (i == from && (i = to) >= ix1) break;
                float px = (float)i + 0.5f;
                float d = box_dist(px, py, bx0, by0, bx1, by1, R), keep = 1.0f;
                if (d - E[STEPS - 1] >= 0.5f) continue;  /* outside the widest */
                for (int k = 0; k < STEPS; k++) keep *= 1.0f - la * cover(d - E[k]);
                blend(c, i, j, rgb, 1.0f - keep);
            }
        }
        return;
    }
    for (int i = STEPS; i >= 1; i--) {
        float e = blur * 0.5f * (float)i / STEPS;
        box_a(c, x - e, y - e, w + 2 * e, h + 2 * e, r + e, rgb, a / STEPS * 1.6f, 0, 0, 1);
    }
}

/* ---- text */

static int utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    int cp = *p++;
    if (cp >= 0xF0 && p[0] && p[1] && p[2]) cp = (cp & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63), p += 3;
    else if (cp >= 0xE0 && p[0] && p[1]) cp = (cp & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63), p += 2;
    else if (cp >= 0xC0 && p[0]) cp = (cp & 31) << 6 | (p[0] & 63), p += 1;
    *s = (const char *)p;
    return cp;
}

/* Letters drawn once and kept: the HUD redraws its numbers several times a second and the overlay its pages, and
 * making a letter from the font's outlines is most of what text costs. A letter is kept per font, size, character
 * and a quarter-pixel position (where it starts between two pixels: drawn at the nearest quarter, as font
 * renderers do). Each thread that draws text has its own (the present thread: the HUD and the overlay; the Ark Book's
 * painter), so there is no lock. When the table fills (sizes change with the window), it is emptied and fills again. */
enum { GLYPH_SLOTS = 4096, GLYPH_SUBPIXELS = 4 };
typedef struct {
    float px;
    int cp;
    uint8_t font, sub, used;
    int16_t x0, y0, w, h;  /* the letter's box from the pen on the baseline; w or h 0: nothing to draw */
    uint8_t *bm;
} Glyph;
static _Thread_local Glyph *glyphs;  /* GLYPH_SLOTS of them */
static _Thread_local int glyphs_used;
static _Thread_local NSVGrasterizer *rast;

static void glyphs_empty(void) {
    for (int i = 0; glyphs && i < GLYPH_SLOTS; i++) free(glyphs[i].bm);
    if (glyphs) memset(glyphs, 0, GLYPH_SLOTS * sizeof *glyphs);
    glyphs_used = 0;
}

void ui_rest(void) {
    glyphs_empty();
    free(glyphs), glyphs = NULL;
    if (rast) nsvgDeleteRasterizer(rast);
    rast = NULL;
}

static const Glyph *glyph_get(const stbtt_fontinfo *fi, int f, float px, float sc, int cp, int sub) {
    uint32_t bits;
    memcpy(&bits, &px, sizeof bits);
    uint32_t h = (uint32_t)cp * 2654435761u ^ bits * 40503u ^ (uint32_t)(f * GLYPH_SUBPIXELS + sub) * 2246822519u;
    static const Glyph nothing;
    if (!glyphs && !(glyphs = calloc(GLYPH_SLOTS, sizeof *glyphs))) return &nothing;
    for (;;) {
        for (uint32_t k = 0; k < GLYPH_SLOTS; k++) {
            Glyph *g = &glyphs[(h + k) & (GLYPH_SLOTS - 1)];
            if (g->used && g->cp == cp && g->px == px && g->font == f && g->sub == sub) return g;
            if (g->used) continue;
            if (glyphs_used >= GLYPH_SLOTS * 3 / 4) break;  /* full enough: empty it below */
            float sx = (float)sub / GLYPH_SUBPIXELS;
            int x0, y0, x1, y1;
            stbtt_GetCodepointBitmapBoxSubpixel(fi, cp, sc, sc, sx, 0, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            *g = (Glyph){.px = px, .cp = cp, .font = (uint8_t)f, .sub = (uint8_t)sub, .used = 1,
                         .x0 = (int16_t)x0, .y0 = (int16_t)y0};
            if (gw > 0 && gh > 0 && gw <= 512 && gh <= 512 && (g->bm = malloc((size_t)gw * (size_t)gh))) {
                stbtt_MakeCodepointBitmapSubpixel(fi, g->bm, gw, gh, gw, sc, sc, sx, 0, cp);
                g->w = (int16_t)gw, g->h = (int16_t)gh;
            }
            glyphs_used++;
            return g;
        }
        glyphs_empty();
    }
}

/* draws (c not NULL) or measures str from x on baseline base, image pixels; track: extra space after each letter */
static float text_run(const UiCanvas *c, int f, float px, float x, float base, const char *str, uint32_t rgb,
                      float track) {
    if (!fonts_ready() || f < 0 || f >= UI_FONTS) return 0;
    const stbtt_fontinfo *fi = &fonts[f];
    float sc = stbtt_ScaleForMappingEmToPixels(fi, px);
    float pen = x;
    int prev = 0;
    for (const char *p = str; *p;) {
        int cp = utf8_next(&p);
        if (prev) pen += (float)stbtt_GetCodepointKernAdvance(fi, prev, cp) * sc;
        int adv, lsb;
        stbtt_GetCodepointHMetrics(fi, cp, &adv, &lsb);
        int fb;
        if (cp > 32 && !stbtt_FindGlyphIndex(fi, cp)) {
            if ((fb = fallback_for(cp)) >= 0) {
                const stbtt_fontinfo *ff = &fallback_fonts[fb];
                float fsc = stbtt_ScaleForMappingEmToPixels(ff, px);
                int fadv, flsb;
                stbtt_GetCodepointHMetrics(ff, cp, &fadv, &flsb);
                if (c) {
                    float fx = floorf(pen);
                    int sub = (int)((pen - fx) * GLYPH_SUBPIXELS + 0.5f);
                    if (sub == GLYPH_SUBPIXELS) sub = 0, fx += 1;  /* rounds up to the next whole pixel */
                    const Glyph *g = glyph_get(ff, UI_FALLBACK_FONT + fb, px, fsc, cp, sub);
                    if (g->w > 0) {
                        int gx = (int)fx + g->x0, gy = (int)floorf(base + 0.5f) + g->y0;
                        for (int j = 0; j < g->h; j++)
                            for (int i = 0; i < g->w; i++) {
                                uint8_t a = g->bm[j * g->w + i];
                                if (a) blend(c, gx + i, gy + j, rgb, (float)a / 255.0f);
                            }
                    }
                }
                pen += (float)fadv * fsc + track;
                prev = 0;
                continue;
            }
            /* a letter the built-in fonts don't have (they hold Western letters only, third_party/fonts): a small
             * box in its place, so typed text never turns into blank space. */
            float bw = px * 0.55f;
            if (c) {
                float bx0 = floorf(pen + px * 0.08f), by0 = floorf(base - px * 0.68f + 0.5f), bh = px * 0.68f;
                float t = px * 0.07f > 1 ? px * 0.07f : 1;
                for (int j = 0; j < (int)bh; j++)
                    for (int i = 0; i < (int)bw; i++)
                        if (i < t || j < t || i >= (int)bw - t || j >= (int)bh - t) blend(c, (int)bx0 + i, (int)by0 + j, rgb, 0.7f);
            }
            pen += bw + px * 0.16f + track;
            prev = 0;
            continue;
        }
        if (c && cp > 32) {
            float fx = floorf(pen);
            int sub = (int)((pen - fx) * GLYPH_SUBPIXELS + 0.5f);
            if (sub == GLYPH_SUBPIXELS) sub = 0, fx += 1;  /* rounds up to the next whole pixel */
            const Glyph *g = glyph_get(fi, f, px, sc, cp, sub);
            if (g->w > 0) {
                int gx = (int)fx + g->x0, gy = (int)floorf(base + 0.5f) + g->y0;
                for (int j = 0; j < g->h; j++)
                    for (int i = 0; i < g->w; i++) {
                        uint8_t a = g->bm[j * g->w + i];
                        if (a) blend(c, gx + i, gy + j, rgb, (float)a / 255.0f);
                    }
            }
        }
        pen += (float)adv * sc + track;
        prev = cp;
    }
    return pen - x;
}

float ui_text_w(int f, float px, const char *str) { return text_run(NULL, f, px, 0, 0, str, 0, 0); }

float ui_baseline(int f, float px, float lh) {
    if (!fonts_ready()) return 0;
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&fonts[f], &asc, &desc, &gap);
    float sc = stbtt_ScaleForMappingEmToPixels(&fonts[f], px);
    return (lh - (float)(asc - desc) * sc) * 0.5f + (float)asc * sc;
}

float ui_text(const UiCanvas *c, int f, float px, float x, float y, float lh, const char *str, uint32_t rgb) {
    if (!fonts_ready()) return 0;
    const stbtt_fontinfo *fi = &fonts[f];
    int asc, desc, gap;
    stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    float sc = stbtt_ScaleForMappingEmToPixels(fi, px);
    float content = (float)(asc - desc) * sc;  /* in design units */
    if (lh <= 0) lh = content + (float)gap * sc;  /* "normal" */
    float base = y + (lh - content) * 0.5f + (float)asc * sc;
    float S = c->s;
    float w = text_run(c, f, px * S, c->ox + x * S, c->oy + base * S, str, rgb, 0);
    return w / S;
}

void ui_text_in(const UiCanvas *c, int f, float px, float x, float y, float w, float h, int align, const char *str,
                uint32_t rgb) {
    float tw = align ? ui_text_w(f, px, str) : 0;
    float tx = align == 1 ? x + (w - tw) * 0.5f : align == 2 ? x + w - tw : x;
    ui_text(c, f, px, tx, y, h, str, rgb);
}

/* text broken into lines at spaces to fit w; track_em: letter spacing in ems (CSS letter-spacing) */
float ui_text_wrap(const UiCanvas *c, int f, float px, float track_em, float x, float y, float w, float lh, int align,
                   const char *str, uint32_t rgb) {
    if (!fonts_ready()) return 0;
    const stbtt_fontinfo *fi = &fonts[f];
    int asc, desc, gap;
    stbtt_GetFontVMetrics(fi, &asc, &desc, &gap);
    float sc = stbtt_ScaleForMappingEmToPixels(fi, px), track = track_em * px;
    float content = (float)(asc - desc) * sc;
    if (lh <= 0) lh = content + (float)gap * sc;
    char line[512];
    float ty = y;
    const char *p = str;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        /* the longest run of words that fits */
        size_t best = 0, n = 0;
        for (;;) {
            size_t e = n;
            while (p[e] && p[e] != ' ') e++;
            if (e >= sizeof line) break;
            memcpy(line, p, e), line[e] = 0;
            if (best && text_run(NULL, f, px, 0, 0, line, 0, track) > w) break;
            best = e;
            if (!p[e]) break;
            n = e + 1;
        }
        if (!best) best = strlen(p) < sizeof line - 1 ? strlen(p) : sizeof line - 1;
        memcpy(line, p, best), line[best] = 0;
        if (c) {
            float lw = text_run(NULL, f, px, 0, 0, line, 0, track) - track;
            float lx = align == 1 ? x + (w - lw) * 0.5f : align == 2 ? x + w - lw : x;
            float base = ty + (lh - content) * 0.5f + (float)asc * sc;
            text_run(c, f, px * c->s, c->ox + lx * c->s, c->oy + base * c->s, line, rgb, track * c->s);
        }
        ty += lh, p += best;
    }
    return ty - y;
}

/* the width of str[from, to) */
static float span_w(int f, float px, const char *str, int from, int to) {
    char buf[1024];
    int n = to - from < (int)sizeof buf - 1 ? to - from : (int)sizeof buf - 1;
    memcpy(buf, str + from, (size_t)n), buf[n] = 0;
    return text_run(NULL, f, px, 0, 0, buf, 0, 0);
}

static float last_caret_x;

float ui_text_caret_x(void) { return last_caret_x; }

enum { EDIT_MAX_LINES = 64 };

/* Breaks str into wrapped lines fitting width w: words (with the spaces after them) while they fit; a word wider than
 * the box breaks between UTF-8 letters. Shared by ui_text_edit and ui_text_offset_at so drawing and mouse clicks
 * always break lines identically. Also computes the caret's line (*out_cl) and first visible line (*out_first). */
static int layout_edit_lines(int f, float px, float w, int max_lines, const char *str, int cursor,
                             int start[EDIT_MAX_LINES], int end[EDIT_MAX_LINES], int *out_cl, int *out_first) {
    int n = 0, len = (int)strlen(str);
    int ls = 0, i = 0;
    while (n < EDIT_MAX_LINES) {
        int le = ls;  /* the line so far: [ls, le) */
        i = ls;
        while (i < len) {
            int we = i;
            while (we < len && str[we] != ' ') we++;
            while (we < len && str[we] == ' ') we++;
            if (span_w(f, px, str, ls, we) <= w || le == ls) {
                if (le == ls && span_w(f, px, str, ls, we) > w) {  /* one long word: as many letters as fit */
                    int k = ls;
                    while (k < we) {
                        int nk = k + 1;
                        while (nk < we && (str[nk] & 0xC0) == 0x80) nk++;
                        if (k > ls && span_w(f, px, str, ls, nk) > w) break;
                        k = nk;
                    }
                    le = k;
                    break;
                }
                le = we, i = we;
            } else break;
        }
        start[n] = ls, end[n] = le, n++;
        if (le >= len) break;
        ls = le;
    }
    /* the caret's line: the last whose range holds it (at a break, the next line's start) */
    int cl = n - 1;
    if (cursor >= 0)
        for (int k = 0; k < n; k++)
            if (cursor >= start[k] && (cursor < end[k] || k == n - 1)) {
                cl = k;
                break;
            }
    int first = 0;  /* the lines shown: the caret's always among them */
    if (max_lines > 0 && cl >= max_lines) first = cl - max_lines + 1;
    *out_cl = cl, *out_first = first;
    return n;
}

float ui_text_edit(const UiCanvas *c, int f, float px, float x, float y, float w, float lh, int max_lines,
                   const char *str, int cursor, int sel_anchor, uint32_t rgb, uint32_t caret, uint32_t sel_color) {
    if (cursor >= 0) last_caret_x = x;
    else last_caret_x = 0;
    int start[EDIT_MAX_LINES], end[EDIT_MAX_LINES], cl, first;
    int n = layout_edit_lines(f, px, w, max_lines, str, cursor, start, end, &cl, &first);
    int shown = 0;
    int has_sel = sel_anchor >= 0 && cursor >= 0 && sel_anchor != cursor;
    int sel_min = sel_anchor < cursor ? sel_anchor : cursor;
    int sel_max = sel_anchor > cursor ? sel_anchor : cursor;
    for (int k = first; k < n && (max_lines <= 0 || shown < max_lines); k++, shown++) {
        float ly = y + (float)shown * lh;
        if (c) {
            if (has_sel) {
                int o_start = start[k] > sel_min ? start[k] : sel_min;
                int o_end = end[k] < sel_max ? end[k] : sel_max;
                if (o_end > o_start) {
                    float sx0 = x + span_w(f, px, str, start[k], o_start);
                    float sx1 = x + span_w(f, px, str, start[k], o_end);
                    ui_rect(c, sx0, ly, sx1 - sx0, lh, sel_color, 0.35f);
                }
            }
            char buf[1024];
            int m = end[k] - start[k] < (int)sizeof buf - 1 ? end[k] - start[k] : (int)sizeof buf - 1;
            memcpy(buf, str + start[k], (size_t)m), buf[m] = 0;
            ui_text(c, f, px, x, ly, lh, buf, rgb);
            if (cursor >= 0 && k == cl) {
                float cx = x + span_w(f, px, str, start[k], cursor);
                last_caret_x = cx;
                ui_rect(c, cx, ly + lh * 0.15f, 2, lh * 0.7f, caret, 1);
            }
        }
    }
    return (float)(shown ? shown : 1) * lh;
}

int ui_text_offset_at(int f, float px, float x, float y, float w, float lh, int max_lines,
                      const char *str, int cursor, float mx, float my) {
    int start[EDIT_MAX_LINES], end[EDIT_MAX_LINES], cl, first;
    int n = layout_edit_lines(f, px, w, max_lines, str, cursor, start, end, &cl, &first);
    if (n == 0) return 0;
    int visible = max_lines > 0 && n - first > max_lines ? max_lines : n - first;
    if (visible <= 0) visible = 1;

    int line_idx = (int)floorf((my - y) / lh);
    if (line_idx < 0) line_idx = 0;
    if (line_idx >= visible) line_idx = visible - 1;
    int k = first + line_idx;
    if (k >= n) k = n - 1;

    float rel_x = mx - x;
    if (rel_x <= 0) return start[k];
    int line_start = start[k], line_end = end[k];
    if (rel_x >= span_w(f, px, str, line_start, line_end)) return line_end;

    int cur_p = line_start;
    while (cur_p < line_end) {
        int next_p = cur_p + 1;
        while (next_p < line_end && (str[next_p] & 0xC0) == 0x80) next_p++;
        float x0 = span_w(f, px, str, line_start, cur_p);
        float x1 = span_w(f, px, str, line_start, next_p);
        if (rel_x < (x0 + x1) * 0.5f) return cur_p;
        cur_p = next_p;
    }
    return line_end;
}

/* ---- images */

void ui_image(const UiCanvas *c, const uint8_t *rgba, int iw, int ih, float x, float y, float w, float h, float r) {
    if (!rgba || iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    float s = c->s;
    float x0 = c->ox + x * s, y0 = c->oy + y * s, x1 = x0 + w * s, y1 = y0 + h * s, R = r * s;
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    for (int j = iy0 < 0 ? 0 : iy0; j < iy1 && j < c->h; j++)
        for (int i = ix0 < 0 ? 0 : ix0; i < ix1 && i < c->w; i++) {
            float px = (float)i + 0.5f, py = (float)j + 0.5f;
            float co = cover(box_dist(px, py, x0, y0, x1, y1, R));
            if (co <= 0) continue;
            /* bilinear */
            float u = (px - x0) / (x1 - x0) * (float)iw - 0.5f, v = (py - y0) / (y1 - y0) * (float)ih - 0.5f;
            int u0 = u < 0 ? 0 : (int)u, v0 = v < 0 ? 0 : (int)v;
            /* an antialiased edge pixel's centre lies just outside the box: keep the read inside the image */
            if (u0 > iw - 1) u0 = iw - 1;
            if (v0 > ih - 1) v0 = ih - 1;
            int u1 = u0 + 1 < iw ? u0 + 1 : u0, v1 = v0 + 1 < ih ? v0 + 1 : v0;
            float fu = u < 0 ? 0 : u - (float)u0, fv = v < 0 ? 0 : v - (float)v0;
            const uint8_t *a = rgba + ((size_t)v0 * iw + u0) * 4, *b = rgba + ((size_t)v0 * iw + u1) * 4;
            const uint8_t *cc = rgba + ((size_t)v1 * iw + u0) * 4, *d = rgba + ((size_t)v1 * iw + u1) * 4;
            float col[4];
            for (int k = 0; k < 4; k++)
                col[k] = (a[k] * (1 - fu) + b[k] * fu) * (1 - fv) + (cc[k] * (1 - fu) + d[k] * fu) * fv;
            uint32_t rgb = (uint32_t)(col[0] + 0.5f) << 16 | (uint32_t)(col[1] + 0.5f) << 8 | (uint32_t)(col[2] + 0.5f);
            blend(c, i, j, rgb, co * col[3] / 255.0f);
        }
}

/* ---- icons */

void ui_icon(const UiCanvas *c, const char *elements, float x, float y, float size, float stroke, uint32_t rgb) {
    char svg[2048];
    snprintf(svg, sizeof svg,
             "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\">"
             "<g fill=\"none\" stroke=\"#000000\" stroke-width=\"%g\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
             "%s</g></svg>",
             (double)stroke, elements);
    NSVGimage *im = nsvgParse(svg, "px", 96.0f);
    if (!im) return;
    if (!rast) rast = nsvgCreateRasterizer();
    int n = (int)ceilf(size * c->s) + 2;
    unsigned char *buf = rast && n > 0 && n < 1024 ? calloc((size_t)n * (size_t)n, 4) : NULL;
    if (buf) {
        float fx = c->ox + x * c->s, fy = c->oy + y * c->s;
        int ix = (int)floorf(fx), iy = (int)floorf(fy);
        nsvgRasterize(rast, im, fx - (float)ix, fy - (float)iy, size * c->s / 24.0f, buf, n, n, n * 4);
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                int a = buf[((size_t)j * (size_t)n + (size_t)i) * 4 + 3];
                if (a) blend(c, ix + i, iy + j, rgb, (float)a / 255.0f);
            }
        free(buf);
    }
    nsvgDelete(im);
}

/* A straight line with round ends: every pixel by its distance to the segment, so only the line's own box is
 * touched (the controller view's lines from a button to its name). */
void ui_line(const UiCanvas *c, float x0, float y0, float x1, float y1, float w, uint32_t rgb, float a) {
    float ax = c->ox + x0 * c->s, ay = c->oy + y0 * c->s, bx = c->ox + x1 * c->s, by = c->oy + y1 * c->s;
    float hw = w * c->s * 0.5f, dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    int ix0 = (int)floorf((ax < bx ? ax : bx) - hw - 1), ix1 = (int)ceilf((ax > bx ? ax : bx) + hw + 1);
    int iy0 = (int)floorf((ay < by ? ay : by) - hw - 1), iy1 = (int)ceilf((ay > by ? ay : by) + hw + 1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > c->w) ix1 = c->w;
    if (iy1 > c->h) iy1 = c->h;
    for (int j = iy0; j < iy1; j++)
        for (int i = ix0; i < ix1; i++) {
            float px = (float)i + 0.5f - ax, py = (float)j + 0.5f - ay;
            float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            float qx = px - dx * t, qy = py - dy * t;
            float co = cover(sqrtf(qx * qx + qy * qy) - hw);
            if (co > 0) blend(c, i, j, rgb, co * a);
        }
}

/* A shape from SVG elements, as ui_icon but any size and filled or stroked as each element says (fill="#000", or
 * stroke="#000" with a stroke-width): the view box is vw wide and drawn over the box (x, y, w, h). */
void ui_shape(const UiCanvas *c, const char *elements, float x, float y, float w, float h, float vw, uint32_t rgb) {
    char svg[2048];
    float vh = vw * h / w;
    snprintf(svg, sizeof svg,
             "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%g\" height=\"%g\" viewBox=\"0 0 %g %g\">"
             "<g fill=\"none\" stroke-linecap=\"round\" stroke-linejoin=\"round\">%s</g></svg>",
             (double)vw, (double)vh, (double)vw, (double)vh, elements);
    NSVGimage *im = nsvgParse(svg, "px", 96.0f);
    if (!im) return;
    if (!rast) rast = nsvgCreateRasterizer();
    int nx = (int)ceilf(w * c->s) + 2, ny = (int)ceilf(h * c->s) + 2;
    unsigned char *buf = rast && nx > 0 && ny > 0 && nx < 8192 && ny < 8192 ? calloc((size_t)nx * (size_t)ny, 4) : NULL;
    if (buf) {
        float fx = c->ox + x * c->s, fy = c->oy + y * c->s;
        int ix = (int)floorf(fx), iy = (int)floorf(fy);
        nsvgRasterize(rast, im, fx - (float)ix, fy - (float)iy, w * c->s / vw, buf, nx, ny, nx * 4);
        for (int j = 0; j < ny; j++)
            for (int i = 0; i < nx; i++) {
                int a = buf[((size_t)j * (size_t)nx + (size_t)i) * 4 + 3];
                if (a) blend(c, ix + i, iy + j, rgb, (float)a / 255.0f);
            }
        free(buf);
    }
    nsvgDelete(im);
}
