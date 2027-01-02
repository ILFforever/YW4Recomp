/* The Arks from the game's files (arkfiles.h). One thread uses this at a time. */
#include "arkfiles.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arks.h"
#include "modmerge.h"
#include "romfs.h"

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- a game file: a mod's loose copy, else the archive's */
static uint8_t *game_file(const char *path, const char *archive, size_t *n) {
    const char *loose = romfs_host_path(path), *cpk = romfs_host_path(archive);
    if (!loose) return cpk ? cpk_read_file(cpk, path, n) : NULL;
    FILE *f = fopen(loose, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    uint8_t *b = size > 0 ? malloc((size_t)size) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    *n = b ? (size_t)size : 0;
    return b;
}

/* ---- .cfg.bin (modmerge.c tells the format): the entries one by one */
typedef struct {
    const uint8_t *b;
    size_t n, at, strings;
    uint32_t left;
    /* the entry it is at */
    uint32_t name;
    int count;
    const uint8_t *types, *values;
} Cfg;

static void cfg_open(Cfg *c, const uint8_t *b, size_t n) {
    memset(c, 0, sizeof *c);
    if (!b || n < 16 || le32(b + 4) > n) return;
    c->b = b, c->n = n, c->at = 16, c->strings = le32(b + 4), c->left = le32(b);
}
static int cfg_next(Cfg *c) {
    if (!c->left || c->at + 5 > c->strings) return 0;
    const uint8_t *p = c->b + c->at;
    c->name = le32(p), c->count = p[4], c->types = p + 5;
    size_t v = (c->at + 5 + (size_t)(c->count + 3) / 4 + 3) & ~(size_t)3;
    if (v + 4u * (size_t)c->count > c->strings) return 0;
    c->values = c->b + v, c->at = v + 4u * (size_t)c->count, c->left--;
    return 1;
}
static uint32_t cfg_u32(const Cfg *c, int i) { return i < c->count ? le32(c->values + 4 * i) : 0; }
static const char *cfg_str(const Cfg *c, int i) {  /* NULL: not a string, or an empty one */
    if (i >= c->count || (c->types[i / 4] >> (2 * (i % 4)) & 3)) return NULL;
    uint32_t v = le32(c->values + 4 * i);
    if (v == 0xffffffffu || v >= c->n - c->strings || !memchr(c->b + c->strings + v, 0, c->n - c->strings - v)) return NULL;
    return (const char *)c->b + c->strings + v;
}

/* ---- names and picture names by ID */
typedef struct {
    uint32_t id;
    int order;
    const char *s;
} Entry;
typedef struct {
    Entry *e;
    int n, cap;
} Map;
static void map_add(Map *m, uint32_t id, const char *s) {
    if (m->n == m->cap) {
        int cap = m->cap ? 2 * m->cap : 1024;
        Entry *e = realloc(m->e, sizeof *e * (size_t)cap);
        if (!e) return;
        m->e = e, m->cap = cap;
    }
    m->e[m->n] = (Entry){id, m->n, s}, m->n++;
}
static int by_id(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return x->id != y->id ? (x->id > y->id ? 1 : -1) : x->order - y->order;  /* the one read first */
}
static void map_sort(Map *m) { qsort(m->e, (size_t)m->n, sizeof *m->e, by_id); }
static const char *map_get(const Map *m, uint32_t id) {
    int lo = 0, hi = m->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (m->e[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < m->n && m->e[lo].id == id ? m->e[lo].s : NULL;
}

enum { F_NFC, F_BASE0, F_BASE, F_ITEM0, F_ITEM, F_ITEM_TEXT, F_CHARA_TEXT, FILES };
static struct {
    uint8_t *file[FILES];
    Map yokai_model, yokai_name, item_icon, item_name;
    void *made[4096];  /* what arks_read reads, in the shape the game keeps it */
    int nmade;
} af;

static uint8_t *make(size_t n) {
    uint8_t *p = calloc(1, n ? n : 1);
    if (!p || af.nmade == (int)(sizeof af.made / sizeof *af.made)) abort();
    return af.made[af.nmade++] = p;
}
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put_list(uint8_t *p, const uint8_t *list, int n) {
    uint64_t at = (uint64_t)(uintptr_t)list;
    memcpy(p, &at, 8), put32(p + 8, (uint32_t)n);
}

static const char *yokai_name(void *ctx, uint32_t id) { return (void)ctx, map_get(&af.yokai_name, id); }
static const char *item_name(void *ctx, uint32_t id) { return (void)ctx, map_get(&af.item_name, id); }

/* A list of lists that is still being read: sizes aren't known before its end */
typedef struct {
    uint8_t *p;
    int n, size;
} Growing;
static uint8_t *grow(Growing *g) {
    uint8_t *p = realloc(g->p, (size_t)(g->n + 1) * (size_t)g->size);
    if (!p) abort();
    g->p = p;
    memset(p + (size_t)g->n * (size_t)g->size, 0, (size_t)g->size);
    return p + (size_t)g->n++ * (size_t)g->size;
}
static void finish(Growing *g, uint8_t *into) {  /* its list into the last entry of the one above it */
    if (!g->p || !into) return;
    uint8_t *p = make((size_t)g->n * (size_t)g->size);
    memcpy(p, g->p, (size_t)g->n * (size_t)g->size);
    put_list(into, p, g->n);
    free(g->p), g->p = NULL, g->n = 0;
}
#define LAST(g) ((g).n ? (g).p + (size_t)((g).n - 1) * (size_t)(g).size + 8 : NULL)

/* nfc_lottery_config: the rows, the kinds of prizes with their tables, the numbers of draws (arks.c says what each is) */
static uint8_t *read_config(const uint8_t *b, size_t n) {
    Growing rows = {.size = 0x48}, kinds = {.size = 0x18}, tables = {.size = 0x18}, items = {.size = 8},
            groups = {.size = 0x18}, gkinds = {.size = 0x18}, counts = {.size = 8};
    uint8_t *config = make(0xb0);
    Cfg c;
    cfg_open(&c, b, n);
    while (cfg_next(&c)) switch (c.name) {
        case 0x91396cd2: {  /* a row */
            static const int at[][2] = {{0, 0x00}, {1, 0x04}, {2, 0x08}, {4, 0x0c}, {5, 0x10}, {6, 0x14}, {7, 0x18}, {8, 0x1c},
                                        {10, 0x28}, {17, 0x40}};
            uint8_t *r = grow(&rows);
            for (size_t i = 0; i < sizeof at / sizeof *at; i++) put32(r + at[i][1], cfg_u32(&c, at[i][0]));
            r[0x44] = cfg_u32(&c, 3) == 1;
            break;
        }
        case 0x6e51c338:  /* a kind of prize, then its tables and their items */
            finish(&items, LAST(tables)), finish(&tables, LAST(kinds));
            put32(grow(&kinds), cfg_u32(&c, 0));
            break;
        case 0xfc21384c:
            finish(&items, LAST(tables));
            put32(grow(&tables), cfg_u32(&c, 0));
            break;
        case 0x5db15fd1: {
            uint8_t *i = grow(&items);
            put32(i, cfg_u32(&c, 0)), put32(i + 4, (cfg_u32(&c, 1) & 0xffff) | cfg_u32(&c, 2) << 16);
            break;
        }
        case 0x6666a9b8:  /* a group of Arks, its kinds and how many of each are drawn */
            finish(&counts, LAST(gkinds)), finish(&gkinds, LAST(groups));
            put32(grow(&groups), cfg_u32(&c, 0));
            break;
        case 0x8847a46f:
            finish(&counts, LAST(gkinds));
            put32(grow(&gkinds), cfg_u32(&c, 0));
            break;
        case 0xa992b55b: {
            uint8_t *i = grow(&counts);
            put32(i, cfg_u32(&c, 0)), put32(i + 4, cfg_u32(&c, 1));
            break;
        }
        }
    finish(&items, LAST(tables)), finish(&tables, LAST(kinds)), finish(&kinds, config + 0x60);
    finish(&counts, LAST(gkinds)), finish(&gkinds, LAST(groups)), finish(&groups, config + 0xa0);
    finish(&rows, config + 0x40);
    return config;
}

/* chara_base: each Yo-kai, with its model's name (its Ark's picture has it), its name's ID and its battle row */
static uint8_t *read_yokai(const uint8_t *const b[2], const size_t n[2], const Map *text) {
    Growing list = {.size = 0x38}, battles = {.size = 0x14};
    uint8_t *yokai = make(0x70);
    for (int f = 0; f < 2; f++) {
        int first = battles.n;
        Cfg c;
        cfg_open(&c, b[f], n[f]);
        uint32_t id = 0;
        while (cfg_next(&c)) {
            if (c.name == 0xafd7b691) {
                id = cfg_u32(&c, 0);
                if (cfg_str(&c, 1)) map_add(&af.yokai_model, id, cfg_str(&c, 1));
                for (int i = 2; i < c.count && i < 8; i++) {  /* its name: the first of its IDs that is a text */
                    const char *s = cfg_u32(&c, i) ? map_get(text, cfg_u32(&c, i)) : NULL;
                    if (!s) continue;
                    map_add(&af.yokai_name, id, s);
                    break;
                }
            } else if (c.name == 0x5993a72c && id) {  /* where its battle rows are, how many */
                uint8_t *r = grow(&list);
                int at = first + (int)cfg_u32(&c, 0);
                put32(r, id), r[0x2e] = (uint8_t)at, r[0x2f] = (uint8_t)(at >> 8);
                id = 0;
            } else if (c.name == 0x530f114b) {
                uint8_t *r = grow(&battles);
                r[2] = (uint8_t)cfg_u32(&c, 2), r[4] = (uint8_t)cfg_u32(&c, 4), r[5] = (uint8_t)cfg_u32(&c, 5);
            }
        }
    }
    finish(&list, yokai + 0x40), finish(&battles, yokai + 0x60);
    map_sort(&af.yokai_model), map_sort(&af.yokai_name);
    return yokai;
}

static void read_texts(const uint8_t *b, size_t n, Map *m) {
    Cfg c;
    cfg_open(&c, b, n);
    while (cfg_next(&c))
        for (int i = 1; i < c.count; i++)
            if (cfg_str(&c, i)) {
                map_add(m, cfg_u32(&c, 0), cfg_str(&c, i));
                break;
            }
    map_sort(m);
}

static const uint8_t *config_made, *yokai_made;
void arkfiles_open(void) {
    if (config_made) return;
#define DATA "data/common/gamedata.cpk"
#define TEXT "data/common/text/text_jp.cpk"
    static const char *const path[FILES][2] = {
        {"data/common/gamedata/nfc/nfc_lottery_config.cfg.bin", DATA},
        {"data/common/gamedata/character/chara_base_0.00.00.cfg.bin", DATA},
        {"data/common/gamedata/character/chara_base.cfg.bin", DATA},
        {"data/common/gamedata/item/item_config_0.13.66.cfg.bin", DATA},
        {"data/common/gamedata/item/item_config.cfg.bin", DATA},
        {"data/common/text/ja/item_text.cfg.bin", TEXT},
        {"data/common/text/ja/chara_text.cfg.bin", TEXT}};
    size_t n[FILES] = {0};
    for (int i = 0; i < FILES; i++)
        if (!(af.file[i] = game_file(path[i][0], path[i][1], &n[i]))) fprintf(stderr, "yw4: ark book: no %s\n", path[i][0]);
    Map items = {0}, chara = {0};
    read_texts(af.file[F_ITEM_TEXT], n[F_ITEM_TEXT], &items);
    read_texts(af.file[F_CHARA_TEXT], n[F_CHARA_TEXT], &chara);
    for (int f = F_ITEM0; f <= F_ITEM; f++) {  /* each item: its name's ID and its picture's name */
        Cfg c;
        cfg_open(&c, af.file[f], n[f]);
        while (cfg_next(&c)) {
            if (c.count <= 12 || !cfg_str(&c, 11)) continue;
            uint32_t id = cfg_u32(&c, 0);
            map_add(&af.item_icon, id, cfg_str(&c, 11));
            for (int i = 1; i < 5; i++) {
                const char *s = cfg_u32(&c, i) ? map_get(&items, cfg_u32(&c, i)) : NULL;
                if (!s) continue;
                map_add(&af.item_name, id, s);
                break;
            }
        }
    }
    map_sort(&af.item_icon), map_sort(&af.item_name);
    config_made = read_config(af.file[F_NFC], n[F_NFC]);
    const uint8_t *base[2] = {af.file[F_BASE0], af.file[F_BASE]};
    const size_t nbase[2] = {n[F_BASE0], n[F_BASE]};
    yokai_made = read_yokai(base, nbase, &chara);
    free(items.e), free(chara.e);
}

int arkfiles_read(void) {
    arkfiles_open();
    ArkNames names = {NULL, yokai_name, item_name};
    return arks_read(config_made, yokai_made, NULL, &names);
}

/* ---- pictures: .g4tx (tools/yw4/g4tx.py), BC7 in the Switch's block order (tools/yw4/bc7.py, which this follows) */
typedef struct {
    int subsets, partition, rotation, select, color, alpha, endpoint_p, shared_p, index, index2;
} Mode;
static const Mode modes[8] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                              {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                              {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};
/* the format's own tables (Khronos, ARB_texture_compression_bptc) */
static const uint16_t subsets2[64] = {0xcccc, 0x8888, 0xeeee, 0xecc8, 0xc880, 0xfeec, 0xfec8, 0xec80, 0xc800, 0xffec,
    0xfe80, 0xe800, 0xffe8, 0xff00, 0xfff0, 0xf000, 0xf710, 0x8e, 0x7100, 0x8ce, 0x8c, 0x7310, 0x3100, 0x8cce, 0x88c,
    0x3110, 0x6666, 0x366c, 0x17e8, 0xff0, 0x718e, 0x399c, 0xaaaa, 0xf0f0, 0x5a5a, 0x33cc, 0x3c3c, 0x55aa, 0x9696,
    0xa55a, 0x73ce, 0x13c8, 0x324c, 0x3bdc, 0x6996, 0xc33c, 0x9966, 0x660, 0x272, 0x4e4, 0x4e40, 0x2720, 0xc936, 0x936c,
    0x39c6, 0x639c, 0x9336, 0x9cc6, 0x817e, 0xe718, 0xccf0, 0xfcc, 0x7744, 0xee22};
static const uint32_t subsets3[64] = {0xaa685050, 0x6a5a5040, 0x5a5a4200, 0x5450a0a8, 0xa5a50000, 0xa0a05050, 0x5555a0a0,
    0x5a5a5050, 0xaa550000, 0xaa555500, 0xaaaa5500, 0x90909090, 0x94949494, 0xa4a4a4a4, 0xa9a59450, 0x2a0a4250,
    0xa5945040, 0xa425054, 0xa5a5a500, 0x55a0a0a0, 0xa8a85454, 0x6a6a4040, 0xa4a45000, 0x1a1a0500, 0x50a4a4, 0xaaa59090,
    0x14696914, 0x69691400, 0xa08585a0, 0xaa821414, 0x50a4a450, 0x6a5a0200, 0xa9a58000, 0x5090a0a8, 0xa8a09050,
    0x24242424, 0xaa5500, 0x24924924, 0x24499224, 0x50a50a50, 0x500aa550, 0xaaaa4444, 0x66660000, 0xa5a0a5a0, 0x50a050a0,
    0x69286928, 0x44aaaa44, 0x66666600, 0xaa444444, 0x54a854a8, 0x95809580, 0x96969600, 0xa85454a8, 0x80959580,
    0xaa141414, 0x96960000, 0xaaaa1414, 0xa05050a0, 0xa0a5a5a0, 0x96000000, 0x40804080, 0xa9a8a9a8, 0xaaaaaa44,
    0x2a4a5254};
static const uint8_t anchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8,
    15, 2, 8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15,
    15, 15, 15, 2, 2, 15};
static const uint8_t anchor3a[64] = {3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8,
    8, 6, 8, 5, 15, 15, 8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13,
    15, 12, 3, 3};
static const uint8_t anchor3b[64] = {15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15,
    8, 3, 15, 6, 10, 15, 15, 10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 3, 15, 15, 8};
static const uint8_t weights[5][16] = {[2] = {0, 21, 43, 64},
                                       [3] = {0, 9, 18, 27, 37, 46, 55, 64},
                                       [4] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64}};
static int bits(const uint8_t *b, int *at, int n) {
    int v = 0;
    for (int i = 0; i < n; i++, (*at)++) v |= (b[*at >> 3] >> (*at & 7) & 1) << i;
    return v;
}
static void bc7_block(const uint8_t *b, uint8_t out[16][4]) {
    int at = 0, mode = 0;
    while (mode < 8 && !(b[0] >> mode & 1)) mode++;
    if (mode == 8) {
        for (int i = 0; i < 16; i++) out[i][0] = out[i][1] = out[i][2] = 0, out[i][3] = 255;
        return;
    }
    const Mode *m = &modes[mode];
    at = mode + 1;
    int part = bits(b, &at, m->partition), rot = bits(b, &at, m->rotation), sel = bits(b, &at, m->select), n = 2 * m->subsets;
    int ep[6][4], cb = m->color, ab = m->alpha, ch = ab ? 4 : 3;
    for (int k = 0; k < 3; k++)
        for (int e = 0; e < n; e++) ep[e][k] = bits(b, &at, cb);
    for (int e = 0; e < n; e++) ep[e][3] = ab ? bits(b, &at, ab) : 255;
    if (m->endpoint_p || m->shared_p) {
        int p = 0;
        for (int e = 0; e < n; e++) {
            if (m->endpoint_p || !(e & 1)) p = bits(b, &at, 1);
            for (int k = 0; k < ch; k++) ep[e][k] = ep[e][k] << 1 | p;
        }
        cb++, ab += ab ? 1 : 0;
    }
    for (int e = 0; e < n; e++) {
        for (int k = 0; k < 3; k++) ep[e][k] = (ep[e][k] << (8 - cb) & 255) | (ep[e][k] << (8 - cb) & 255) >> cb;
        if (ab) ep[e][3] = (ep[e][3] << (8 - ab) & 255) | (ep[e][3] << (8 - ab) & 255) >> ab;
    }
    const uint8_t *cw = weights[m->index], *aw = weights[ab && m->index2 ? m->index2 : m->index];
    int cpos = at, apos = at + 16 * m->index - m->subsets;
    for (int i = 0; i < 16; i++) {
        int s = m->subsets == 2 ? subsets2[part] >> i & 1 : m->subsets == 3 ? (int)(subsets3[part] >> (2 * i) & 3) : 0;
        int anchor = !i || (m->subsets == 2 && i == anchor2[part]) || (m->subsets == 3 && (i == anchor3a[part] || i == anchor3b[part]));
        int i0 = bits(b, &cpos, m->index - anchor), wc = cw[i0], wa = cw[i0];
        if (ab && m->index2) {
            int i1 = bits(b, &apos, m->index2 - !i);
            wc = sel ? aw[i1] : cw[i0], wa = sel ? cw[i0] : aw[i1];
        }
        const int *e0 = ep[2 * s], *e1 = ep[2 * s + 1];
        for (int k = 0; k < 3; k++) out[i][k] = (uint8_t)((e0[k] * (64 - wc) + e1[k] * wc + 32) >> 6);
        out[i][3] = (uint8_t)((e0[3] * (64 - wa) + e1[3] * wa + 32) >> 6);
        if (rot) {
            uint8_t t = out[i][rot - 1];
            out[i][rot - 1] = out[i][3], out[i][3] = t;
        }
    }
}

typedef struct {
    char path[96];
    uint8_t *b;
    size_t n;
} Sheet;
static Sheet sheets[16];
static int nsheets;
#define MENU "data/nx/menu/"
/* A sheet, kept to cut the next picture from */
static const Sheet *sheet(const char *path) {
    for (int i = 0; i < nsheets; i++)
        if (!strcmp(sheets[i].path, path)) return &sheets[i];
    if (nsheets == (int)(sizeof sheets / sizeof *sheets)) return NULL;
    Sheet *s = &sheets[nsheets++];
    snprintf(s->path, sizeof s->path, "%s", path);
    s->b = game_file(path, "data/common/menu/menu.cpk", &s->n);
    if (!s->b || s->n < 0x80 || memcmp(s->b, "G4TX", 4)) free(s->b), s->b = NULL, s->n = 0;
    return s;
}
/* The name of the sheet's i-th picture; NULL past the last */
static const char *sheet_name(const Sheet *s, int i) {
    if (!s || !s->b || i >= le16(s->b + 0x22)) return NULL;
    size_t at = 4u * (size_t)(le16(s->b + 0x0a) + le16(s->b + 0x46));
    if (at + 2 * (size_t)i + 2 > s->n) return NULL;
    at += le16(s->b + at + 2 * (size_t)i);
    return at < s->n && memchr(s->b + at, 0, s->n - at) ? (const char *)s->b + at : NULL;
}
/* The part (x, y, w, h) of the sheet's k-th texture (w 0: all of it). across: how many pixels it is drawn across, for its
 * smallest level that has them (0: the largest). */
static ArkPicture cut(const Sheet *s, int k, int x, int y, int w, int h, int across) {
    ArkPicture none = {0};
    if (!s || !s->b) return none;
    const uint8_t *t = s->b, *end = s->b + s->n;
    for (;; t += 8) {
        while (t + 0x100 < end && memcmp(t, "NXTCH000", 8)) t += 4;
        if (t + 0x100 >= end) return none;
        if (!k--) break;
    }
    int tw = (int)le32(t + 0x14), th = (int)le32(t + 0x18), level = 0, levels = (int)le32(t + 0x28);
    if (tw <= 0 || th <= 0 || tw > 8192 || th > 8192) return none;
    while (across > 0 && level + 1 < levels && level < 15 && tw / 2 >= across && th > 1) tw /= 2, th /= 2, level++;
    int wb = (tw + 3) / 4, hb = (th + 3) / 4, gobs = (hb + 7) / 8, bh = 0;
    while ((1 << bh) < gobs && bh < 4) bh++;
    while (bh > 0 && (8 << (bh - 1)) >= hb) bh--;
    size_t gob_row = (size_t)((wb * 16 + 63) / 64) * (512u << bh);
    if (!w) x = y = 0, w = tw, h = th;
    if (x < 0 || y < 0 || x + w > tw || y + h > th) return none;
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return none;
    size_t start = 0x100 + (size_t)(level ? le32(t + 0x30 + 4 * level) : 0);
    if (start >= (size_t)(end - t)) return free(px), none;
    const uint8_t *data = t + start;
    for (int by = y / 4; by <= (y + h - 1) / 4; by++)
        for (int bx = x / 4; bx <= (x + w - 1) / 4; bx++) {
            int yi = by & 7, xb = bx * 16, xi = xb & 63;
            size_t off = (size_t)(by >> 3 >> bh) * gob_row + (size_t)(xb >> 6) * (512u << bh) + (size_t)(by >> 3 & ((1 << bh) - 1)) * 512 +
                         (size_t)(xi >> 5 << 8 | yi >> 1 << 6 | (yi & 1) << 4 | (xi >> 4 & 1) << 5);
            uint8_t c[16][4] = {{0}};
            if (data + off + 16 <= end) bc7_block(data + off, c);
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 4; i++) {
                    int px_ = bx * 4 + i - x, py = by * 4 + j - y;
                    if (px_ >= 0 && py >= 0 && px_ < w && py < h) memcpy(px + ((size_t)py * (size_t)w + (size_t)px_) * 4, c[j * 4 + i], 4);
                }
        }
    return (ArkPicture){px, w, h};
}
static ArkPicture halve(ArkPicture p) {  /* in place: each 2x2 to its mean */
    int w = p.w / 2, h = p.h / 2;
    uint8_t *px = (uint8_t *)p.px;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *a = px + ((size_t)(2 * y) * (size_t)p.w + (size_t)(2 * x)) * 4, *b = a + (size_t)p.w * 4, *q[4] = {a, a + 4, b, b + 4};
            uint32_t c[4] = {0};
            for (int i = 0; i < 4; i++) {
                c[3] += q[i][3];
                for (int k = 0; k < 3; k++) c[k] += (uint32_t)q[i][k] * q[i][3];
            }
            uint8_t *o = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            for (int k = 0; k < 3; k++) o[k] = (uint8_t)(c[3] ? (c[k] + c[3] / 2) / c[3] : 0);
            o[3] = (uint8_t)((c[3] + 2) / 4);
        }
    return (ArkPicture){px, w, h};
}
static ArkPicture trim(ArkPicture p) {  /* frees p's pixels */
    int x0 = p.w, y0 = p.h, x1 = 0, y1 = 0;
    for (int y = 0; y < p.h; y++)
        for (int x = 0; x < p.w; x++)
            if (p.px[((size_t)y * (size_t)p.w + (size_t)x) * 4 + 3] > 2) {
                x0 = x < x0 ? x : x0, x1 = x + 1 > x1 ? x + 1 : x1, y0 = y < y0 ? y : y0, y1 = y + 1;
            }
    ArkPicture o = {0};
    uint8_t *q = x1 > x0 ? malloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4) : NULL;
    if (q) {
        for (int y = y0; y < y1; y++)
            memcpy(q + (size_t)(y - y0) * (size_t)(x1 - x0) * 4, p.px + ((size_t)y * (size_t)p.w + (size_t)x0) * 4, (size_t)(x1 - x0) * 4);
        o = (ArkPicture){q, x1 - x0, y1 - y0};
    }
    free((void *)p.px);
    return o;
}

static ArkPicture item_picture(const char *icon) {
    static const char *const files[] = {"01", "02", "03a", "03b", "04"};
    for (size_t f = 0; f < sizeof files / sizeof *files; f++) {
        char path[96];
        snprintf(path, sizeof path, MENU "200_icon/17_icon_item/icon_item%s.g4tx", files[f]);
        const Sheet *s = sheet(path);
        const char *name;
        for (int i = 0; (name = sheet_name(s, i)); i++)
            if (!strcmp(name, icon)) return trim(cut(s, i, 0, 0, 0, 0, 0));
    }
    return (ArkPicture){0};
}
static ArkPicture badge_picture(const char *record) {  /* a part of the game's sheet of common icons */
    const Sheet *s = sheet(MENU "200_icon/15_icon_common/icon_common.g4tx");
    const char *name;
    for (int i = 1; (name = sheet_name(s, i)); i++) {
        size_t at = 4u * (size_t)(le16(s->b + 0x0a) + le16(s->b + 0x42)) + (size_t)(i - 1) * 24 + 4;
        if (strcmp(name, record) || at + 8 > s->n) continue;
        return trim(cut(s, 0, le16(s->b + at), le16(s->b + at + 2), le16(s->b + at + 4), le16(s->b + at + 6), 0));
    }
    return (ArkPicture){0};
}

/* A blank Ark (the game's own, from Ark Scan's screen) with rays and a picture in its window, where a Yo-kai's has its art */
static void over(uint8_t *o, const float c[3], float a) {  /* straight alpha over an opaque pixel */
    for (int k = 0; k < 3; k++) o[k] = (uint8_t)(o[k] * (1 - a) + c[k] * a + 0.5f);
}
static ArkPicture key_picture(int color, uint32_t in) {
    static const int cell[5][2] = {{-1, 0}, {0, 1}, {2, 1}, {1, 1}, {2, 0}};
    static const uint8_t ray[5][2][3] = {{{255, 226, 120}, {176, 104, 10}}, {{214, 140, 255}, {74, 20, 120}}, {{255, 150, 110}, {130, 16, 24}},
                                         {{150, 200, 235}, {34, 70, 110}}, {{120, 190, 255}, {22, 60, 140}}};
    if (color < 0 || color > 4) return (ArkPicture){0};
    ArkPicture p = color == ARKKEY_GOLD ? cut(sheet(MENU "113_nfc/113_nfc00/nfc00_05/nfc00_05.g4tx"), 0, 0, 0, 0, 0, 0)
                                        : cut(sheet(MENU "113_nfc/113_nfc00/nfc00_04/nfc00_04_icon_ark01.g4tx"), 0, cell[color][0] * 260,
                                              cell[color][1] * 260, 256, 256, 0);
    if (!p.px || p.w != 256 || p.h != 256) return free((void *)p.px), (ArkPicture){0};
    uint8_t *px = (uint8_t *)p.px;
    enum { CX = 128, CY = 90, R = 56 };
    static uint8_t in_window[256][256];
    static uint16_t todo[256 * 256];
    memset(in_window, 0, sizeof in_window);
    int n = 0;
    uint8_t base[4];
    memcpy(base, px + (CY * 256 + CX) * 4, 4);
    todo[n++] = CY << 8 | CX, in_window[CY][CX] = 1;
    while (n) {  /* the window: what is one colour round its middle */
        int at = todo[--n], x = at & 255, y = at >> 8;
        static const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (int k = 0; k < 4; k++) {
            int a = x + d[k][0], b = y + d[k][1];
            if (abs(a - CX) > R || abs(b - CY) > R || in_window[b][a]) continue;
            const uint8_t *q = px + (b * 256 + a) * 4;
            if (abs(q[0] - base[0]) + abs(q[1] - base[1]) + abs(q[2] - base[2]) > 24) continue;
            in_window[b][a] = 1, todo[n++] = (uint16_t)(b << 8 | a);
        }
    }
    ArkPicture art = {0};
    const char *icon = in ? map_get(&af.item_icon, in) : NULL;
    if (icon) art = item_picture(icon);
    float fit = art.px ? 88.0f / (float)(art.w > art.h ? art.w : art.h) : 0;
    for (int y = 1; y < 255; y++)
        for (int x = 1; x < 255; x++) {
            uint8_t *o = px + (y * 256 + x) * 4;
            if (in_window[y][x] || in_window[y - 1][x] || in_window[y + 1][x] || in_window[y][x - 1] || in_window[y][x + 1]) {
                float dx = (float)(x - CX), dy = (float)(y - CY), far = sqrtf(dx * dx + dy * dy) / 60, c[3];
                float t = (far > 1 ? 1 : far) * 0.8f + (cosf(atan2f(dy, dx) * 12) > 0 ? 0.22f : 0);
                for (int k = 0; k < 3; k++) c[k] = ray[color][0][k] * (1 - fminf(t, 1)) + ray[color][1][k] * fminf(t, 1);
                over(o, c, 1);
            }
            if (!art.px) continue;
            /* the prize, by the mean of the pixels one of ours covers */
            float u0 = ((float)(x - CX) - 0.5f) / fit + (float)art.w / 2, v0 = ((float)(y - CY) - 0.5f) / fit + (float)art.h / 2, sum[4] = {0};
            for (int j = 0; j < 3; j++)
                for (int i = 0; i < 3; i++) {
                    int u = (int)floorf(u0 + ((float)i + 0.5f) / 3 / fit), v = (int)floorf(v0 + ((float)j + 0.5f) / 3 / fit);
                    if (u < 0 || v < 0 || u >= art.w || v >= art.h) continue;
                    const uint8_t *q = art.px + ((size_t)v * (size_t)art.w + (size_t)u) * 4;
                    for (int k = 0; k < 3; k++) sum[k] += (float)q[k] * (float)q[3];
                    sum[3] += q[3];
                }
            if (sum[3] <= 0) continue;
            float c[3] = {sum[0] / sum[3], sum[1] / sum[3], sum[2] / sum[3]}, a = sum[3] / 9 / 255;
            over(o, c, a);
            if (o[3] < a * 255) o[3] = (uint8_t)(a * 255);
        }
    free((void *)art.px);
    return trim(p);
}

static struct {
    int kind;
    uint32_t id, in;
    ArkPicture p;
} pics[512];
static int npics;
static struct {
    uint32_t id, in;
    ArkPicture p;
} big;  /* the last large picture of an Ark: 2 MB each, so never all of them */

uint32_t arkfiles_pictures_print(void) { return romfs_mods_print(MENU "200_icon") * 31 + romfs_mods_print(MENU "113_nfc"); }

ArkPicture arkfiles_picture(int kind, uint32_t id, uint32_t in) {
    static const char *const tribes[7] = {"", "Goriki", "Onnen", "Mononoke", "Tsukumono", "Uwanosora", "Omamori"};
    if (kind == ARKPIC_YOKAI) {  /* to a power of two, so that the same picture serves every place of about that size */
        uint32_t across = in;
        for (in = 64; in < across && in < 4096;) in *= 2;
        if (big.p.px && big.id == id && big.in == in) return big.p;
    }
    for (int i = 0; i < npics; i++)
        if (pics[i].kind == kind && pics[i].id == id && pics[i].in == in) return pics[i].p;
    char name[96];
    const char *s;
    ArkPicture p = {0};
    if (kind == ARKPIC_YOKAI && (s = map_get(&af.yokai_model, id))) {
        snprintf(name, sizeof name, MENU "200_icon/20_icon_ark/icon_ark_%s.g4tx", s);
        Sheet one = {.b = NULL};
        one.b = game_file(name, "data/common/menu/menu.cpk", &one.n);
        if (one.b && one.n > 0x80) p = cut(&one, 0, 0, 0, 0, 0, (int)in);
        while (p.px && p.w / 2 >= (int)in && p.h > 1) p = halve(p);  /* a file without smaller levels */
        int large = p.w > ARKPIC_KEPT;
        if (p.px) p = trim(p);
        free(one.b);
        if (large) {
            free((void *)big.p.px);
            big.id = id, big.in = in, big.p = p;
            return p;
        }
    } else if (kind == ARKPIC_ITEM && (s = map_get(&af.item_icon, id))) p = item_picture(s);
    else if (kind == ARKPIC_TRIBE && id >= 1 && id <= 6) snprintf(name, sizeof name, "icon_Race_%s_01", tribes[id]), p = badge_picture(name);
    else if (kind == ARKPIC_RANK && id >= 1 && id <= 6) snprintf(name, sizeof name, "icon_Rank_%c_01", "EDCBAS"[id - 1]), p = badge_picture(name);
    else if (kind == ARKPIC_SOUL) p = badge_picture("icon_soul_noname01");
    else if (kind == ARKPIC_KEY) p = key_picture((int)id, in);
    if (npics == (int)(sizeof pics / sizeof *pics)) return p;  /* not kept: lost, but there are never so many */
    pics[npics].kind = kind, pics[npics].id = id, pics[npics].in = in, pics[npics].p = p;
    return pics[npics++].p;
}

void arkfiles_done(void) {
    for (int i = 0; i < npics; i++) free((void *)pics[i].p.px);
    for (int i = 0; i < nsheets; i++) free(sheets[i].b);
    for (int i = 0; i < FILES; i++) free(af.file[i]);
    for (int i = 0; i < af.nmade; i++) free(af.made[i]);
    free(af.yokai_model.e), free(af.yokai_name.e), free(af.item_icon.e), free(af.item_name.e);
    free((void *)big.p.px);
    memset(&big, 0, sizeof big);
    npics = nsheets = 0, config_made = yokai_made = NULL;
    memset(&af, 0, sizeof af), memset(sheets, 0, sizeof sheets);
}
