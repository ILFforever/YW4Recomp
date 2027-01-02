/* Packing to BC7 (bc7.h). Mode 6: two end colours of 7 bits a channel, each with one more low bit its channels share, and a
 * 4-bit place on the line between them for each pixel. */
#include "bc7.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const int WEIGHT[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

typedef struct {
    int end[2][4];  /* 8 bits, the low one shared */
    uint8_t at[16];
    int error;
} Block;

/* The ends rounded to what can be stored with low bits p0 and p1, and each pixel's nearest place */
static void fit(const uint8_t px[16][4], const float e[2][4], int p0, int p1, Block *b) {
    const int low[2] = {p0, p1};
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 4; k++) {
            int v = (int)floorf((e[i][k] - (float)low[i]) / 2 + 0.5f);
            b->end[i][k] = (v < 0 ? 0 : v > 127 ? 127 : v) * 2 + low[i];
        }
    int line[16][4];
    float d[4], len = 0;
    for (int k = 0; k < 4; k++) {
        d[k] = (float)(b->end[1][k] - b->end[0][k]), len += d[k] * d[k];
        for (int j = 0; j < 16; j++) line[j][k] = ((64 - WEIGHT[j]) * b->end[0][k] + WEIGHT[j] * b->end[1][k] + 32) >> 6;
    }
    b->error = 0;
    for (int i = 0; i < 16; i++) {
        float t = 0;
        for (int k = 0; k < 4; k++) t += ((float)px[i][k] - (float)b->end[0][k]) * d[k];
        int near = len > 0 ? (int)(t / len * 15 + 0.5f) : 0, best = 1 << 30;
        near = near < 0 ? 0 : near > 15 ? 15 : near;
        for (int j = near > 0 ? near - 1 : 0; j <= near + 1 && j < 16; j++) {  /* the places aren't quite evenly spread */
            int err = 0;
            for (int k = 0; k < 4; k++) err += (px[i][k] - line[j][k]) * (px[i][k] - line[j][k]);
            if (err < best) best = err, b->at[i] = (uint8_t)j;
        }
        b->error += best;
    }
}

/* The ends that suit the chosen places best (least squares) */
static int refit(const uint8_t px[16][4], const Block *b, float e[2][4]) {
    float aa = 0, ab = 0, bb = 0, ax[4] = {0}, bx[4] = {0};
    for (int i = 0; i < 16; i++) {
        float t = (float)WEIGHT[b->at[i]] / 64, s = 1 - t;
        aa += s * s, ab += s * t, bb += t * t;
        for (int k = 0; k < 4; k++) ax[k] += s * (float)px[i][k], bx[k] += t * (float)px[i][k];
    }
    float det = aa * bb - ab * ab;
    if (fabsf(det) < 1e-4f) return 0;
    for (int k = 0; k < 4; k++) {
        float p = (ax[k] * bb - bx[k] * ab) / det, q = (bx[k] * aa - ax[k] * ab) / det;
        e[0][k] = p < 0 ? 0 : p > 255 ? 255 : p, e[1][k] = q < 0 ? 0 : q > 255 ? 255 : q;
    }
    return 1;
}

static void put(uint64_t w[2], int *at, int v, int n) {
    int i = *at >> 6, from = *at & 63;
    w[i] |= (uint64_t)v << from;
    if (from + n > 64) w[i + 1] |= (uint64_t)v >> (64 - from);
    *at += n;
}
static void store(const Block *b, uint8_t *out) {
    uint64_t w[2] = {0, 0};
    int at = 0, turn = b->at[0] > 7;  /* the first pixel's place has 3 bits: the ends swap when it needs the fourth */
    put(w, &at, 64, 7);
    for (int k = 0; k < 4; k++) put(w, &at, b->end[turn][k] >> 1, 7), put(w, &at, b->end[!turn][k] >> 1, 7);
    put(w, &at, b->end[turn][0] & 1, 1), put(w, &at, b->end[!turn][0] & 1, 1);
    for (int i = 0; i < 16; i++) put(w, &at, turn ? 15 - b->at[i] : b->at[i], i ? 4 : 3);
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)(w[i >> 3] >> (i & 7) * 8);
}

static void pack_block(const uint8_t px[16][4], uint8_t *out) {
    float mean[4] = {0}, e[2][4];
    int opaque = 1, one = 1;
    for (int i = 0; i < 16; i++) {
        opaque &= px[i][3] == 255, one &= !memcmp(px[i], px[0], 4);
        for (int k = 0; k < 4; k++) mean[k] += (float)px[i][k] / 16;
    }
    Block best = {.error = 1 << 30}, b;
    if (one && opaque) {  /* one colour, as most of the paper: exact (but for 0, which becomes 1), half way between two */
        for (int k = 0; k < 4; k++) {
            int v = px[0][k], odd = v & 1;
            best.end[0][k] = odd ? v : v ? v - 1 : 1, best.end[1][k] = odd ? v : v + 1;
        }
        memset(best.at, 8, sizeof best.at);
        store(&best, out);
        return;
    }
    /* the line the colours lie along: through their mean, the way they differ most */
    float cov[4][4] = {{0}}, v[4] = {0};
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 4; k++)
            for (int m = 0; m < 4; m++) cov[k][m] += ((float)px[i][k] - mean[k]) * ((float)px[i][m] - mean[m]);
    int widest = 0;
    for (int k = 1; k < 4; k++) widest = cov[k][k] > cov[widest][widest] ? k : widest;
    memcpy(v, cov[widest], sizeof v);
    for (int r = 0; r < 5; r++) {
        float n[4] = {0}, len = 0;
        for (int k = 0; k < 4; k++) {
            for (int m = 0; m < 4; m++) n[k] += cov[k][m] * v[m];
            len = fmaxf(len, fabsf(n[k]));
        }
        for (int k = 0; k < 4 && len > 0; k++) v[k] = n[k] / len;
    }
    float len = v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3], lo = 0, hi = 0;
    for (int i = 0; i < 16 && len > 0; i++) {
        float t = 0;
        for (int k = 0; k < 4; k++) t += ((float)px[i][k] - mean[k]) * v[k] / len;
        lo = fminf(lo, t), hi = fmaxf(hi, t);
    }
    for (int k = 0; k < 4; k++) {
        float p = mean[k] + lo * v[k], q = mean[k] + hi * v[k];
        e[0][k] = p < 0 ? 0 : p > 255 ? 255 : p, e[1][k] = q < 0 ? 0 : q > 255 ? 255 : q;
    }
    for (int r = 0; r < 2; r++) {
        for (int p = opaque ? 3 : 0; p < 4; p++) {  /* opaque stays so: 255 needs both low bits */
            fit(px, e, p & 1, p >> 1, &b);
            if (b.error < best.error) best = b;
        }
        if (!best.error || !refit(px, &best, e)) break;
    }
    store(&best, out);
}

void bc7_pack(const uint8_t *rgba, uint32_t w, uint32_t h, uint8_t *out) {
    for (uint32_t y = 0; y < h; y += 4)
        for (uint32_t x = 0; x < w; x += 4, out += 16) {
            uint8_t px[16][4];
            for (uint32_t i = 0; i < 16; i++) {  /* past the edge: the edge again */
                uint32_t sx = x + (i & 3) < w ? x + (i & 3) : w - 1, sy = y + (i >> 2) < h ? y + (i >> 2) : h - 1;
                memcpy(px[i], rgba + ((size_t)sy * w + sx) * 4, 4);
            }
            pack_block(px, out);
        }
}

size_t bc7_picture_size(uint32_t w, uint32_t h, uint32_t levels) {
    size_t n = 0;
    for (uint32_t i = 0; i < levels; i++) n += bc7_size(w >> i, h >> i);
    return n;
}

Bc7Picture bc7_picture(uint8_t *rgba, uint32_t w, uint32_t h) {
    Bc7Picture p = {.w = w, .h = h, .levels = 1};
    while (p.levels < 5 && w >> p.levels && h >> p.levels) p.levels++;
    uint8_t *to = p.data = malloc(bc7_picture_size(w, h, p.levels));
    for (uint32_t i = 0; to && i < p.levels; i++) {
        uint32_t lw = w >> i, lh = h >> i, half_w = lw / 2, half_h = lh / 2;
        bc7_pack(rgba, lw, lh, to);
        to += bc7_size(lw, lh);
        for (uint32_t y = 0; y < half_h && i + 1 < p.levels; y++)  /* written behind what is still to be read */
            for (uint32_t x = 0; x < half_w; x++) {
                const uint8_t *a = rgba + ((size_t)2 * y * lw + 2 * x) * 4, *b = a + (size_t)lw * 4;
                uint8_t *o = rgba + ((size_t)y * half_w + x) * 4;
                for (int k = 0; k < 4; k++) o[k] = (uint8_t)((a[k] + a[k + 4] + b[k] + b[k + 4] + 2) >> 2);
            }
    }
    return p;
}
