/* The Ark Book's contents and its pages' drawing (arkbook.h). */
#include "arkbook.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_timer.h>

#include "arkfiles.h"
#include "book3d.h"
#include "romfs.h"

/* ---- what is on which page */
enum {  /* items the rules below name, by the game's IDs */
    ONE_CHANCE_ARK = 0x1bf3ce67, RAINBOW_ARK = 0x8570e3e9, PLATINUM_DOLL = 0x4fd645da, ONI_EGG_M = 0xa4c37006
};
static int rare(uint32_t id) {
    static const uint32_t ids[] = {ONE_CHANCE_ARK, 0x02e8ff26, 0x351616ba, 0x599b3fa9, 0x2c0d27fb, 0x80b868f7,  /* Five-Star Ark and Coin, Holy Exporb, One-Star and Oni Coin */
                                   0x74c3a178, ONI_EGG_M, 0xbdd84147, 0x99a359b6, 0x49a388c8};  /* the Oni Eggs, the better Oni Coins */
    for (size_t i = 0; i < sizeof ids / sizeof *ids; i++)
        if (ids[i] == id) return 1;
    return 0;
}
static float chance(const Ark *a, uint32_t id) {
    for (int i = 0; i < a->nprizes; i++)
        if (a->prize[i].id == id) return a->prize[i].chance;
    return 0;
}
static int always(const ArkPrize *p) { return p->chance > 0.9995f; }

static uint32_t top_prize(const Ark *a) {
    if (a->soul) return 0;
    if (a->own && chance(a, a->own) > 0) return a->own;
    if (chance(a, ONE_CHANCE_ARK) > 0.9995f) return ONE_CHANCE_ARK;
    return a->nprizes ? a->prize[a->nprizes - 1].id : 0;  /* the likeliest are first */
}
static int tier(const Ark *a) {
    if (chance(a, ONE_CHANCE_ARK) > 0.9995f) return ARKTIER_SURE;
    if (chance(a, RAINBOW_ARK) > 0.5f) return ARKTIER_ARKS;
    return chance(a, PLATINUM_DOLL) > 0.2f || chance(a, ONI_EGG_M) > 0 ? ARKTIER_HIGH : ARKTIER_PLAIN;
}
/* How good a tribe's Ark is among its kind: the best one left is the one used */
static float worth(const Ark *a) {
    float w = 0;
    for (int i = 0; i < a->nprizes; i++)
        if (rare(a->prize[i].id)) w += a->prize[i].chance * (a->prize[i].id == ONE_CHANCE_ARK ? 9.0f : 3.0f);
    return w;
}
static int same_prizes(const Ark *a, const Ark *b) {
    if (a->nprizes != b->nprizes || a->daily != b->daily) return 0;
    for (int i = 0; i < a->nprizes; i++)
        if (a->prize[i].id != b->prize[i].id || fabsf(a->prize[i].chance - b->prize[i].chance) > 0.0005f) return 0;
    return 1;
}
static int tab_of(const Ark *a) {
    if (a->kind == ARK_YOKAI || a->kind == ARK_TRIBE) return a->tribe ? ARKTAB_TRIBE + a->tribe - 1 : ARKTAB_SPECIAL;
    return a->kind == ARK_PRIZE ? ARKTAB_SPECIAL : ARKTAB_GENERAL;
}
static int by_place(const void *x, const void *y) {
    const ArkEntry *a = x, *b = y;
    int ta = tab_of(&a->line.ark), tb = tab_of(&b->line.ark);
    if (ta != tb) return ta - tb;
    if (ta < ARKTAB_SPECIAL && a->line.ark.kind != b->line.ark.kind) return a->line.ark.kind == ARK_TRIBE ? 1 : -1;  /* the tribe's own last */
    if (ta == ARKTAB_SPECIAL && a->line.ark.kind != b->line.ark.kind) return a->line.ark.kind == ARK_YOKAI ? 1 : -1;
    if (a->tier != b->tier) return a->tier - b->tier;
    return (a->line.first > b->line.first) - (a->line.first < b->line.first);
}

void arkbook_fill(ArkBook *b) {
    memset(b, 0, sizeof *b);
    ArkLine *lines = malloc(sizeof *lines * ARKS_MAX);
    if (!lines) return;
    int n = arks_lines(NULL, 0, lines, ARKS_MAX);
    for (int i = 0; i < n && i < ARKS_MAX; i++) {
        const Ark *a = &lines[i].ark;
        ArkEntry *into = NULL;
        for (int k = 0; k < b->nentries && !into; k++) {
            const Ark *o = &b->entry[k].line.ark;
            if (o->kind != a->kind) continue;
            if (a->kind == ARK_TRIBE ? o->tribe == a->tribe : same_prizes(a, o) && o->yokai == a->yokai && o->own == a->own) into = &b->entry[k];
        }
        if (into) {  /* one place for all a tribe's Arks, and for those that give the same: the best one left is shown */
            ArkLine *o = &into->line;
            int count = o->count + lines[i].count, left = o->left + lines[i].left;
            uint32_t first = o->first < lines[i].first ? o->first : lines[i].first;
            if ((lines[i].left && !o->left) || (!lines[i].left == !o->left && worth(a) > worth(&o->ark))) *o = lines[i];
            o->count = count, o->left = left, o->first = first;
        } else if (b->nentries < ARKBOOK_ENTRIES) {
            b->entry[b->nentries++].line = lines[i];
        }
    }
    free(lines);
    for (int i = 0; i < b->nentries; i++) {
        ArkEntry *e = &b->entry[i];
        if (e->line.ark.kind == ARK_ITEMS) e->tier = (uint8_t)tier(&e->line.ark);
        e->top = top_prize(&e->line.ark);
    }
    qsort(b->entry, (size_t)b->nentries, sizeof *b->entry, by_place);
    for (int i = 0; i < b->nentries;) {
        int tab = tab_of(&b->entry[i].line.ark), end = i, parts;
        while (end < b->nentries && tab_of(&b->entry[end].line.ark) == tab) end++;
        parts = (end - i + ARKBOOK_PER_PAGE - 1) / ARKBOOK_PER_PAGE;
        for (int p = 1; p <= parts && b->nspreads < ARKBOOK_SPREADS; p++, i += ARKBOOK_PER_PAGE)
            b->spread[b->nspreads++] = (ArkSpread){tab, p, parts, i, end - i < ARKBOOK_PER_PAGE ? end - i : ARKBOOK_PER_PAGE};
        i = end;
    }
}

/* ---- the drawing */
enum {
    PAPER = 0xf8efdb, PAPER_DARK = 0xe2d3b2, INK = 0x33161a, RED = 0x82232a, RED_DEEP = 0x5d151b, RED_BRIGHT = 0xa3252e, GOLD = 0xd0a066,
    SLOT = 0xeadcbd, SLOT_EDGE = 0xdccba4, BROWN = 0x6b5a3e, LABEL = 0xa3352f, BLUE = 0x3a62a8
};
static uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t o = 0;
    for (int k = 0; k < 24; k += 8)
        o |= (uint32_t)((float)(a >> k & 255) * (1 - t) + (float)(b >> k & 255) * t + 0.5f) << k;
    return o;
}

static void paper(const UiCanvas *c, int left) {
    float w = ARKBOOK_PAGE_W, h = ARKBOOK_PAGE_H, step = 1 / c->s;
    ui_box(c, 0, 0, w, h, 12, PAPER, 0, 0);
    ui_rect(c, left ? w - 20 : 0, 0, 20, h, PAPER, 1);  /* square at the spine */
    for (float d = 0; d < w * 0.30f; d += step) {       /* the paper dips towards it */
        float x = left ? w - d - step : d;
        ui_rect(c, x, 0, step, h, mix(PAPER_DARK, PAPER, d / (w * 0.30f)), 1);
    }
}

static void picture(const UiCanvas *c, ArkPicture p, float x, float y, float w, float h) {  /* whole, in the middle of the box */
    if (!p.px) return;
    float k = fminf(w / (float)p.w, h / (float)p.h), pw = (float)p.w * k, ph = (float)p.h * k;
    ui_image(c, p.px, p.w, p.h, x + (w - pw) / 2, y + (h - ph) / 2, pw, ph, 0);
}
static ArkPicture entry_picture(const ArkEntry *e, int *key) {
    const Ark *a = &e->line.ark;
    static const int color[] = {[ARKTIER_SURE] = ARKKEY_GOLD, [ARKTIER_ARKS] = ARKKEY_PURPLE, [ARKTIER_HIGH] = ARKKEY_RED, [ARKTIER_PLAIN] = ARKKEY_WHITE};
    *key = a->kind == ARK_YOKAI || a->kind == ARK_ITEMS;  /* an Ark seen whole, its head is what a small place shows */
    if (a->kind == ARK_YOKAI) return arkfiles_picture(ARKPIC_YOKAI, a->yokai, 0);
    if (a->kind == ARK_ITEMS) return arkfiles_picture(ARKPIC_KEY, (uint32_t)color[e->tier], e->top);
    if (a->kind == ARK_PRIZE) return arkfiles_picture(ARKPIC_ITEM, a->own, 0);
    for (int i = 0; i < a->nprizes; i++)  /* a tribe's Ark: it always gives the key it is named after */
        if (!strcmp(a->prize[i].name, a->name)) return arkfiles_picture(ARKPIC_ITEM, a->prize[i].id, 0);
    return arkfiles_picture(ARKPIC_TRIBE, a->tribe, 0);
}
static const char *const tiers[] = {"", "Guaranteed rare", "Gives more Arks", "High tier", "Ordinary"};
static const char *entry_label(const ArkEntry *e) { return e->tier ? tiers[e->tier] : e->line.ark.name; }

/* One line if it fits, else two smaller ones */
static void label(const UiCanvas *c, const char *s, float x, float y, float w, float px, uint32_t rgb) {
    if (ui_text_w(UI_ROUNDED_800, px, s) <= w) {
        ui_text_in(c, UI_ROUNDED_800, px, x, y, w, 20, 1, s, rgb);
        return;
    }
    /* where to break it: at the space, or after the dot of a Japanese name, nearest its middle; without one, between letters */
    size_t n = strlen(s), at = 0;
    for (int pass = 0; pass < 2 && !at; pass++)
        for (size_t i = 1; i < n; i++) {
            int dot = i >= 3 && !memcmp(s + i - 3, "\xe3\x83\xbb", 3), letter = ((unsigned char)s[i] & 0xc0) != 0x80;
            if (pass ? !letter : !(s[i] == ' ' || dot)) continue;
            size_t far = i > n / 2 ? i - n / 2 : n / 2 - i, was = at > n / 2 ? at - n / 2 : n / 2 - at;
            if (!at || far < was) at = i;
        }
    char a[ARK_NAME_MAX];
    snprintf(a, sizeof a, "%.*s", (int)at, s);
    const char *b = s + at + (s[at] == ' ');
    float small = 12;
    while (small > 8 && fmaxf(ui_text_w(UI_ROUNDED_800, small, a), ui_text_w(UI_ROUNDED_800, small, b)) > w) small -= 0.5f;
    ui_text_in(c, UI_ROUNDED_800, small, x, y - 3, w, 12.5f, 1, a, rgb);
    ui_text_in(c, UI_ROUNDED_800, small, x, y + 9.5f, w, 12.5f, 1, b, rgb);
}

static void slot(const UiCanvas *c, const ArkEntry *e, float x, float y, float w, float h, int five, int on) {
    const Ark *a = &e->line.ark;
    if (on) ui_shadow(c, x, y + 3, w, h, 12, 10, 0, 0.25f);
    ui_box(c, x, y, w, h, 12, on ? 0xfff6dc : SLOT, on ? 3 : 2, on ? 0xb3262f : SLOT_EDGE);
    int key;
    ArkPicture p = entry_picture(e, &key);
    float bh = h - 35;
    if (key && p.px) {  /* the head of the Ark: as much of it as the place is high */
        float bw = bh * 0.9f, k = bw / (float)p.w;
        int rows = (int)(bh / k);
        if (rows > p.h) rows = p.h;
        ui_image(c, p.px, p.w, rows, x + (w - bw) / 2, y + 6, bw, (float)rows * k, 0);
    } else {
        picture(c, p, x + 8, y + 6, w - 16, bh - 2);
    }
    label(c, entry_label(e), x + 4, y + h - 27, w - 8, five ? 13.0f : 15.0f, INK);
    if (a->rank) picture(c, arkfiles_picture(ARKPIC_RANK, a->rank, 0), x + w - 32, y + 5, 26, 26);
    if (!e->line.left) {  /* nothing left to use: faded, with a stamp */
        const char *t = a->daily ? "TOMORROW" : "USED";
        uint32_t ink = a->daily ? 0x2d5fa8 : 0xc4342b;
        float px = a->daily ? 12.5f : 17, tw = ui_text_w(UI_ROUNDED_800, px, t) + 16;
        ui_box_alpha(c, x + 2, y + 2, w - 4, h - 4, 10, SLOT, 0.62f);
        ui_box(c, x + (w - tw) / 2, y + 32, tw, 27, 6, 0xfaf3e2, 3, ink);
        ui_text_in(c, UI_ROUNDED_800, px, x, y + 32, w, 27, 1, t, ink);
    }
    if (e->line.left > 1) {
        char t[24];
        snprintf(t, sizeof t, "%d left", e->line.left);
        ui_text(c, UI_GOTHIC_700, 12.5f, x + 8, y + 5, 17, t, BLUE);
    }
}

static void tab_title(const ArkSpread *s, char out[ARK_TRIBE_MAX]) {
    if (s->tab >= ARKTAB_TRIBE && s->tab < ARKTAB_SPECIAL) arks_tribe_name(s->tab - ARKTAB_TRIBE + 1, out);
    else snprintf(out, ARK_TRIBE_MAX, "%s", s->tab == ARKTAB_SPECIAL ? "Special" : s->tab == ARKTAB_GENERAL ? "General" : "Favourites");
}
static void next_label(const ArkBook *b, int spread, char *out, size_t n) {
    char t[ARK_TRIBE_MAX];
    out[0] = 0;
    if (spread < 0 || spread >= b->nspreads) return;
    tab_title(&b->spread[spread], t);
    if (b->spread[spread].parts > 1) snprintf(out, n, "%s %d", t, b->spread[spread].part);
    else snprintf(out, n, "%s", t);
}
static ArkPicture tab_picture(int tab) {
    if (tab >= ARKTAB_TRIBE && tab < ARKTAB_SPECIAL) return arkfiles_picture(ARKPIC_TRIBE, (uint32_t)(tab - ARKTAB_TRIBE + 1), 0);
    return tab == ARKTAB_SPECIAL ? arkfiles_picture(ARKPIC_KEY, ARKKEY_BLUE, 0) : arkfiles_picture(ARKPIC_KEY, ARKKEY_GOLD, ONE_CHANCE_ARK);
}
/* a star in a blank Ark's window (the Special tab, the cover of none) */
static void star(const UiCanvas *c, float cx, float cy, float r, float in, uint32_t rgb) {
    char d[400] = "<path d=\"M";
    for (int i = 0; i < 10; i++) {
        float a = (float)i * 0.6283185f, k = i & 1 ? 50 * in : 50;
        snprintf(d + strlen(d), sizeof d - strlen(d), "%s%.2f %.2f", i ? "L" : "", (double)(50 + k * sinf(a)), (double)(50 - k * cosf(a)));
    }
    snprintf(d + strlen(d), sizeof d - strlen(d), "Z\" fill=\"#000\"/>");
    ui_shape(c, d, cx - r, cy - r, 2 * r, 2 * r, 100, rgb);
}
void arkbook_draw_tab(const UiCanvas *c, int tab, float x, float y, float size) {
    ArkPicture p = tab_picture(tab);
    if (tab < ARKTAB_SPECIAL || !p.px) {
        picture(c, p, x, y, size, size);
        return;
    }
    float k = size / (float)p.w;  /* the head of the Ark */
    int rows = (int)((float)p.w * 1.02f);
    if (rows > p.h) rows = p.h;
    ui_image(c, p.px, p.w, rows, x, y, size, (float)rows * k, 0);
    if (tab != ARKTAB_SPECIAL) return;
    float cy = y + size * 0.57f;
    star(c, x + size / 2, cy, size * 0.30f, 0.5f, 0x4a2800), star(c, x + size / 2, cy, size * 0.25f, 0.5f, 0xffc420);
}

void arkbook_place(int cols, int i, float r[4]) {
    float gap = cols == 5 ? 6 : 7;
    r[2] = (578 - gap * (float)(cols - 1)) / (float)cols, r[3] = 113;
    r[0] = 22 + (float)(i % cols) * (r[2] + gap), r[1] = 69 + (float)(i / cols) * 120;
}

void arkbook_draw_left(const UiCanvas *c, const ArkBook *b, int spread, int sel) {
    paper(c, 1);
    if (spread < 0 || spread >= b->nspreads) return;
    const ArkSpread *s = &b->spread[spread];
    char t[64], title[ARK_TRIBE_MAX];
    tab_title(s, title);
    arkbook_draw_tab(c, s->tab, 22, 12, 40);
    ui_text(c, UI_ROUNDED_800, 29, 74, 14, 38, title, INK);
    if (s->parts > 1) snprintf(t, sizeof t, "Page %d of %d", s->part, s->parts);
    else snprintf(t, sizeof t, s->n == 1 ? "%d Ark" : "%d Arks", s->n);
    ui_text_in(c, UI_GOTHIC_700, 17, 300, 16, 300, 34, 2, t, 0x75664d);
    ui_rect(c, 22, 57, 578, 3, RED_DEEP, 1);
    int cols = s->n > 16 ? 5 : 4;
    for (int i = 0; i < s->n; i++) {
        float r[4];
        arkbook_place(cols, i, r);
        slot(c, &b->entry[s->first + i], r[0], r[1], r[2], r[3], cols == 5, i == sel);
    }
    next_label(b, spread - 1, title, sizeof title);
    if (title[0]) {
        ui_shape(c, "<path d=\"M9 1L2 5.5L9 10Z\" fill=\"#000\"/>", 24, 555, 11, 11, 11, 0x75664d);
        ui_text(c, UI_GOTHIC_700, 14, 39, 551, 20, title, 0x75664d);
    }
}

static void percent(float p, char out[16]) {
    if (p > 0.9995f) snprintf(out, 16, "Always");
    else if (p < 0.01f) snprintf(out, 16, "Under 1%%");
    else snprintf(out, 16, "%d%%", (int)(p * 100 + 0.5f));
}
static ArkPicture prize_picture(uint32_t id) {  /* 0 is the Yo-kai's own soul; the few items without a picture are souls too */
    ArkPicture p = id ? arkfiles_picture(ARKPIC_ITEM, id, 0) : (ArkPicture){0};
    return p.px ? p : arkfiles_picture(ARKPIC_SOUL, 0, 0);
}

/* The rays behind the Ark */
static void halo(const UiCanvas *c, float cx, float cy, float r) {
    for (int i = 0; i < 15; i++) {
        char d[160];
        float a = (float)i * 0.418879f, e = a + 0.2094395f;
        snprintf(d, sizeof d, "<path d=\"M50 50L%.2f %.2fA50 50 0 0 1 %.2f %.2fZ\" fill=\"#000\"/>", (double)(50 + 50 * sinf(a)),
                 (double)(50 - 50 * cosf(a)), (double)(50 + 50 * sinf(e)), (double)(50 - 50 * cosf(e)));
        ui_shape(c, d, cx - r, cy - r, 2 * r, 2 * r, 100, 0xf4dfab);
    }
}

static void gold_card(const UiCanvas *c, float y, ArkPicture p, const char *what, const char *name, const char *right) {
    ui_box(c, 290, y, 312, 68, 13, 0xffd76b, 2, 0xc88a12);
    picture(c, p, 304, y + 7, 54, 54);
    ui_text(c, UI_GOTHIC_700, 14, 369, y + 9, 20, what, 0x7a4d00);
    float room = *right ? 170 : 222, px = 21;
    while (px > 13 && ui_text_w(UI_ROUNDED_800, px, name) > room) px -= 0.5f;
    ui_text(c, UI_ROUNDED_800, px, 369, y + 28, 30, name, INK);
    ui_text_in(c, UI_GOTHIC_700, 16, 500, y, 90, 68, 2, right, BROWN);
}

void arkbook_draw_right(const UiCanvas *c, const ArkBook *b, int entry) {
    paper(c, 0);
    if (entry < 0 || entry >= b->nentries) return;
    const ArkEntry *e = &b->entry[entry];
    const Ark *a = &e->line.ark;
    char t[96], pct[16];
    halo(c, 145, 197, 131);
    int key;
    ArkPicture p = entry_picture(e, &key);
    if (key) picture(c, p, 17, 39, 256, 372);
    else picture(c, p, 40, 92, 210, 210);
    const char *name = a->kind == ARK_ITEMS ? "General Ark" : a->name;
    float px = 30;
    while (px > 17 && ui_text_w(UI_ROUNDED_800, px, name) > 262) px -= 1;
    ui_text_in(c, UI_ROUNDED_800, px, 14, 424, 262, 38, 1, name, INK);
    /* what it is: the tribe, the rank, how many are left */
    char tribe[ARK_TRIBE_MAX] = "";
    if (a->tribe) arks_tribe_name(a->tribe, tribe);
    t[0] = 0;
    if (a->rank) snprintf(t, sizeof t, "Rank %c", "EDCBAS"[a->rank - 1]);
    else if (e->tier) snprintf(t, sizeof t, e->line.count > 1 ? "%s \xc2\xb7 %d left" : "%s", tiers[e->tier], e->line.left);
    else if (e->line.count > 1) snprintf(t, sizeof t, "%d left", e->line.left);
    else if (a->daily) snprintf(t, sizeof t, "Once a day");
    float tw = tribe[0] ? 30 + ui_text_w(UI_GOTHIC_700, 16, tribe) : 0, rw = t[0] ? (a->rank ? 32 : 0) + ui_text_w(UI_GOTHIC_700, 16, t) : 0;
    float x = 145 - (tw + rw + (tw > 0 && rw > 0 ? 16 : 0)) / 2;
    if (tw > 0) {
        picture(c, arkfiles_picture(ARKPIC_TRIBE, a->tribe, 0), x, 467, 24, 24);
        ui_text(c, UI_GOTHIC_700, 16, x + 30, 467, 24, tribe, 0x5d4f3b), x += tw + 16;
    }
    if (a->rank) picture(c, arkfiles_picture(ARKPIC_RANK, a->rank, 0), x, 466, 26, 26), x += 32;
    ui_text(c, UI_GOTHIC_700, 16, x, 467, 24, t, 0x5d4f3b);

    /* what it gives: the one that matters most on gold, then always, rare, the rest */
    const ArkPrize *top = NULL;
    for (int i = 0; i < a->nprizes; i++)
        if (a->prize[i].id == e->top) top = &a->prize[i];
    float y = 32;
    if (a->first_time[0]) {  /* the item the toy is: once in a save */
        gold_card(c, y, prize_picture(a->own), "The first time", a->first_time, "");
        y += 74, top = NULL;
    } else if (top) {
        snprintf(t, sizeof t, top->id ? "%s" : "%s's Soul", top->id ? top->name : a->name);
        percent(top->chance, pct);
        gold_card(c, y, prize_picture(top->id), always(top) ? "Guaranteed" : "Rarest drop", t, always(top) ? "" : pct);
        y += 74;
    }
    /* Every one of them. A list while its rows stay tall enough to read, which is up to 12 prizes; with more, the ones
     * of the same chance share a line, two next to each other, and the chance is said once. */
    static const char *const group[3] = {"Always", "Rare", "Common"};
    int in[3] = {0}, order[ARK_PRIZES_MAX], n = 0, heads = 0;
    for (int g = 0; g < 3; g++) {
        for (int k = 0; k < a->nprizes; k++) {
            int i = g == 1 ? a->nprizes - 1 - k : k;  /* the rare ones: the rarest first */
            const ArkPrize *z = &a->prize[i];
            if (z != top && (always(z) ? 0 : z->chance <= 0.25f && rare(z->id) ? 1 : 2) == g) order[n++] = i, in[g]++;
        }
        heads += in[g] > 0;
    }
    float room = 494 - y - 24 * (float)heads, row = n ? fminf(35, floorf(room / (float)n)) : 35, size = fminf(16.5f, row * 0.62f);
    const float pair = 138;
    int shared = row < 28, run[ARK_PRIZES_MAX];  /* run[j]: how many from the j-th on are on one chance's line */
    int lines = 0, runs = 0;
    for (int g = 0, j = 0, end = 0; g < 3; g++)
        for (end += in[g]; j < end; j += run[j]) {
            char next[16];
            percent(a->prize[order[j]].chance, pct);
            for (run[j] = 1; shared && j + run[j] < end; run[j]++) {
                percent(a->prize[order[j + run[j]]].chance, next);
                if (strcmp(pct, next)) break;
            }
            lines += (run[j] + 1) / 2, runs++;
        }
    if (shared) {
        row = fminf(35, floorf((room - 3 * (float)runs) / (float)lines)), size = 15;
        for (int j = 0; j < n; j += run[j])  /* one size for the page: what its longest name next to another needs */
            for (int m = j; run[j] > 1 && m < j + run[j]; m++)
                while (size > 11 && ui_text_w(UI_GOTHIC_700, size, a->prize[order[m]].name) > pair - 38) size -= 0.25f;
    }
    float icon = fminf(shared ? 27 : 30, row - 1), name_x = shared ? 34 : 40;
    for (int g = 0, j = 0, end = 0; g < 3; g++) {
        if (!in[g]) continue;
        ui_text(c, UI_GOTHIC_700, 15, 290, y + 4, 20, g == 2 && !in[1] ? "Maybe" : group[g], LABEL), y += 24;
        for (end += in[g]; j < end; j += run[j]) {
            for (int m = 0; m < run[j]; m++) {
                const ArkPrize *z = &a->prize[order[j + m]];
                float x = 290 + (float)(m % 2) * pair, at = y + (float)(m / 2) * row, npx = size;
                picture(c, prize_picture(z->id), x + 15 - icon / 2, at + (row - 1 - icon) / 2, icon, icon);
                while (npx > 11 && ui_text_w(UI_GOTHIC_700, npx, z->name) > (run[j] > 1 ? pair - 38 : 212)) npx -= 0.5f;
                ui_text(c, UI_GOTHIC_700, npx, x + name_x, at, row - 1, z->name, INK);
            }
            percent(a->prize[order[j]].chance, pct);
            ui_text_in(c, UI_GOTHIC_700, shared ? 16 : size, 510, y, 92, row - 1, 2, pct, BROWN);
            y += row * (float)((run[j] + 1) / 2) + (shared ? 2 : 0);
            ui_rect(c, 290, y - 1, 312, 1, SLOT_EDGE, 1);
            y += shared ? 1 : 0;
        }
    }
    ui_box(c, 290, 500, 312, 48, 13, e->line.left ? RED_BRIGHT : 0xb9a98a, 0, 0);
    ui_text_in(c, UI_ROUNDED_800, 21, 290, 500, 312, 48, 1, e->line.left ? "Use this Ark" : a->daily ? "Ready again tomorrow" : "Already used", 0xffffff);
    int spread = 0;
    while (spread + 1 < b->nspreads && entry >= b->spread[spread + 1].first) spread++;
    next_label(b, spread + 1, t, sizeof t);
    if (t[0]) {
        ui_text_in(c, UI_GOTHIC_700, 14, 300, 551, 285, 20, 2, t, 0x75664d);
        ui_shape(c, "<path d=\"M2 1L9 5.5L2 10Z\" fill=\"#000\"/>", 589, 555, 11, 11, 11, 0x75664d);
    }
}

/* ---- the covers: plain red board with flat gold lines, as the series' own books of medals look; the signs are ours */
static const char *const signs[12] = {
    "M0 0H12V4H4V12H0Z", "M0 12V0H4V8H12V12Z", "M6 0L12 12H0Z", "M0 0H12L6 12Z", "M6 2a4 4 0 1 0 .01 0Z", "M0 0H4V12H0ZM7 0H11V12H7Z",
    "M0 0H12V12H8V4H4V12H0Z", "M0 0H12V4H8V12H4V4H0Z", "M4 0H8V4H12V8H8V12H4V8H0V4H4Z", "M0 5H12V8H0Z", "M0 0H12V4H0ZM0 8H12V12H0Z",
    "M6 0L12 6L6 12L0 6Z"};
static void sign(const UiCanvas *c, int i, float x, float y) {
    char d[160];
    snprintf(d, sizeof d, "<path d=\"%s\" fill=\"#000\"/>", signs[i]);
    ui_shape(c, d, x, y, 18, 18, 12, GOLD);
}
/* A tribe's sign stamped in gold: its bright parts stay, its dark lines are left out */
static void stamped(const UiCanvas *c, int tribe, float cx, float cy, float r) {
    char d[128];
    snprintf(d, sizeof d, "<circle cx=\"32\" cy=\"32\" r=\"30\" stroke=\"#000\" stroke-width=\"2.4\"/>");
    ui_shape(c, d, cx - r * 32 / 30, cy - r * 32 / 30, r * 64 / 30, r * 64 / 30, 64, GOLD);
    ArkPicture p = arkfiles_picture(ARKPIC_TRIBE, (uint32_t)tribe, 0);
    uint8_t *q = p.px ? malloc((size_t)p.w * (size_t)p.h * 4) : NULL;
    if (!q) return;
    size_t n = (size_t)p.w * (size_t)p.h, count[256] = {0}, all = 0;
    for (size_t i = 0; i < n; i++)
        if (p.px[i * 4 + 3] > 200) count[(p.px[i * 4] * 77 + p.px[i * 4 + 1] * 150 + p.px[i * 4 + 2] * 29) >> 8]++, all++;
    int most = 255;
    for (size_t above = 0; most > 40 && (above += count[most]) < all / 5; most--) {}
    for (size_t i = 0; i < n; i++) {
        float l = (float)((p.px[i * 4] * 77 + p.px[i * 4 + 1] * 150 + p.px[i * 4 + 2] * 29) >> 8) / (float)most;
        float a = fminf(1, fmaxf(0, (l - 0.32f) / 0.35f));
        q[i * 4] = GOLD >> 16 & 255, q[i * 4 + 1] = GOLD >> 8 & 255, q[i * 4 + 2] = GOLD & 255, q[i * 4 + 3] = (uint8_t)(a * p.px[i * 4 + 3]);
    }
    picture(c, (ArkPicture){q, p.w, p.h}, cx - r * 0.76f, cy - r * 0.76f, r * 1.52f, r * 1.52f);
    free(q);
}
static void corner(const UiCanvas *c, float x, float y, int fx, int fy) {
    char d[700];
    snprintf(d, sizeof d, "<g transform=\"translate(%d %d) scale(%d %d)\"><path fill=\"#000\" d=\"M0 0H47V38H20V26H34V13H14V70H0Z"
             "M0 102H19V124H9V113H0ZM0 128H9V138H19V149H0ZM0 154H19L9.5 168ZM5 192H14L9.5 222Z\"/><circle cx=\"9\" cy=\"86\" r=\"8.5\" fill=\"#000\"/>"
             "<circle cx=\"9.5\" cy=\"180\" r=\"8\" fill=\"#000\"/></g>", fx < 0 ? 47 : 0, fy < 0 ? 222 : 0, fx, fy);
    ui_shape(c, d, fx < 0 ? x - 47 : x, fy < 0 ? y - 222 : y, 47, 222, 47, GOLD);
}

void arkbook_draw_cover(const UiCanvas *c) {
    float w = ARKBOOK_COVER_W, h = ARKBOOK_COVER_H, step = 1 / c->s;
    ui_box(c, 0, 0, w, h, 3, RED_DEEP, 0, 0);
    ui_rect(c, 2, 2, w - 4, h - 4, RED, 1);
    const float ox = 3, oy = 3;  /* the drawing is 632 x 598 */
    static const float line[4][2] = {{30, 7}, {42, 2}, {561, 7}, {554, 2}};
    for (int i = 0; i < 4; i++) ui_rect(c, 2, oy + line[i][0], w - 4, line[i][1], GOLD, 1);
    corner(c, ox + 64, oy + 60, 1, 1), corner(c, ox + 612, oy + 60, -1, 1), corner(c, ox + 64, oy + 538, 1, -1), corner(c, ox + 612, oy + 538, -1, -1);
    static const uint8_t row[14] = {8, 4, 3, 9, 7, 11, 4, 2, 0, 10, 5, 1, 4, 8};
    for (int k = 0; k < 2; k++) {
        float y = oy + (k ? 496 : 60);
        ui_rect(c, ox + 132, y - 1.3f, 412, 2.6f, GOLD, 1), ui_rect(c, ox + 132, y + 40.7f, 412, 2.6f, GOLD, 1);
        for (int i = 0; i < 14; i++) sign(c, row[i], ox + 180 + 23 * (float)i, y + 12);
    }
    static const float at[6][2] = {{200, 160}, {150, 300}, {200, 440}, {476, 160}, {526, 300}, {476, 440}};
    for (int t = 0; t < 6; t++) stamped(c, t + 1, ox + at[t][0], oy + at[t][1], 30);
    /* the Ark, in one double line; its box here is 240 x 420, its middle at (120, 160), 1.14 as large */
    static const char out[] = "M95 363L145 363L145 333L175 333L175 304L145 304L145 240L170 240L209 201L209 119L170 80L70 80L31 119L31 201L70 240"
                              "L95 240L95 274L79 274L79 304L95 304Z";
    char d[1200];
    float x = ox + 338 - 120, y = oy + 258 - 160;
    snprintf(d, sizeof d, "<path d=\"%s\" stroke=\"#000\" stroke-width=\"15\"/>", out);
    ui_shape(c, d, x, y, 240, 420, 240, GOLD);
    snprintf(d, sizeof d, "<path d=\"%s\" stroke=\"#000\" stroke-width=\"10.4\"/>", out);
    ui_shape(c, d, x, y, 240, 420, 240, RED);
    ui_shape(c, "<path d=\"M61 133L86 108L154 108L179 133L179 187L154 212L86 212L61 187Z\" stroke=\"#000\" stroke-width=\"2.6\"/>"
                "<circle cx=\"120\" cy=\"55\" r=\"18.2\" stroke=\"#000\" stroke-width=\"2.6\"/>"
                "<circle cx=\"120\" cy=\"55\" r=\"10.6\" stroke=\"#000\" stroke-width=\"2.6\"/>", x, y, 240, 420, 240, GOLD);
    star(c, x + 120, y + 162, 36.5f, 0.44f, GOLD);
    static const float mark[4][2] = {{4, 80}, {11, 102}, {3, 124}, {4, 146}};
    for (int i = 0; i < 4; i++) sign(c, (int)mark[i][0], x + 111, y + 160 + mark[i][1] * 1.14f);
    /* light from the upper left, and the fold by the spine */
    for (float e = 0; e < h; e += step) ui_rect(c, 0, e, w, step, e < h * 0.4f ? 0xffb9a5 : 0x2a0408, e < h * 0.4f ? 0.09f * (1 - e / (h * 0.4f)) : 0.22f * (e / h - 0.4f) / 0.6f);
    for (float e = 0; e < 34; e += step) {
        float k = e / 34, a = k < 0.3f ? 0.4f * (1 - k / 0.3f) : k > 0.72f ? 0.33f * (k - 0.72f) / 0.28f : 0;
        ui_rect(c, e, 0, step, h, 0, a);
    }
}

static void lining(const UiCanvas *c, int spine_right) {
    float w = ARKBOOK_COVER_W, h = ARKBOOK_COVER_H, step = 1 / c->s;
    ui_rect(c, 0, 0, w, h, RED, 1);
    float x0 = spine_right ? 5 : 0, x1 = spine_right ? w : w - 5;
    for (float e = 5; e < h - 5; e += step) ui_rect(c, x0, e, x1 - x0, step < h - 5 - e ? step : h - 5 - e, mix(0x4a3289, 0x33205f, e / h), 1);
}
void arkbook_draw_lining(const UiCanvas *c) {
    lining(c, 1);
    float w = ARKBOOK_COVER_W, step = 1 / c->s;
    for (float e = 0; e < 50; e += step) ui_rect(c, w - e - step, 5, step, ARKBOOK_COVER_H - 10, 0, 0.3f * (1 - e / 50) * (1 - e / 50));
}
void arkbook_draw_board(const UiCanvas *c) {
    lining(c, 0);
    for (int i = 0; i < 158; i++)  /* the sheets' edges, seen past the page */
        ui_rect(c, 598 + (float)i * 0.2f, 16, 0.2f, 572, i / 10 & 1 ? 0xd8c8a4 : 0xf0e4c8, 1);
}

/* ---- yw4 --make-ark-book */
static uint8_t *canvas(UiCanvas *c, int w, int h, float s) {
    *c = (UiCanvas){NULL, (int)((float)w * s + 0.5f), (int)((float)h * s + 0.5f), s, 0, 0};
    return c->px = calloc((size_t)c->w * (size_t)c->h, 4);
}
static int put(FILE *f, int number, const UiCanvas *c) {
    Bc7Picture p = bc7_picture(c->px, (uint32_t)c->w, (uint32_t)c->h);
    uint32_t head[4] = {(uint32_t)number, p.w, p.h, p.levels};
    size_t n = bc7_picture_size(p.w, p.h, p.levels);
    int bad = !p.data || fwrite(head, sizeof head, 1, f) != 1 || fwrite(p.data, 1, n, f) != n;
    free(p.data);
    return bad;
}

int arkbook_save(const ArkBook *now, const char *out, void (*between)(void)) {
    static ArkBook b;
    b = *now;
    for (int i = 0; i < b.nentries; i++) b.entry[i].line.left = b.entry[i].line.count, b.entry[i].line.ark.used = 0;
    const float s = 1.6f;  /* the book at 2560 x 1080; drawn again sharper when it lies open on a larger screen */
    char part[1024];
    snprintf(part, sizeof part, "%s.part", out);
    FILE *f = fopen(part, "wb");
    if (!f) return fprintf(stderr, "yw4: ark book: cannot write %s\n", part), 1;
    uint32_t head[5] = {ARKBOOK_MAGIC, ARKBOOK_FORMAT, (uint32_t)(2 * b.nspreads + 4), (uint32_t)b.nspreads, arkbook_print(&b)};
    int bad = fwrite(head, sizeof head, 1, f) != 1;
    for (int i = 0; i < 2 * b.nspreads + 4 && !bad; i++) {
        UiCanvas c;
        int number = i < 2 * b.nspreads ? i : BOOK_COVER + i - 2 * b.nspreads, cover = number >= BOOK_COVER && number != BOOK_BLANK;
        if (!canvas(&c, cover ? ARKBOOK_COVER_W : ARKBOOK_PAGE_W, cover ? ARKBOOK_COVER_H : ARKBOOK_PAGE_H, s)) { bad = 1; break; }
        if (number == BOOK_COVER) arkbook_draw_cover(&c);
        else if (number == BOOK_LINING) arkbook_draw_lining(&c);
        else if (number == BOOK_BOARD) arkbook_draw_board(&c);
        else if (number == BOOK_BLANK) arkbook_draw_right(&c, &b, -1);
        else if (i & 1) arkbook_draw_right(&c, &b, b.spread[i / 2].first);
        else arkbook_draw_left(&c, &b, i / 2, -1);
        bad = put(f, number, &c);
        free(c.px);
        if (between) between();
    }
    bad |= fclose(f) != 0;
    if (!bad && !(remove(out), rename(part, out))) return 0;
    return remove(part), fprintf(stderr, "yw4: ark book: cannot write %s\n", out), 1;
}

int arkbook_make(const char *romfs, const char *out) {
    uint64_t t0 = SDL_GetTicks();
    if (romfs_open(romfs)) return 1;
    uint64_t t1 = SDL_GetTicks();
    int n = arkfiles_read();
    if (!n) return fprintf(stderr, "yw4: ark book: no Arks in the game's files\n"), 1;
    static ArkBook b;
    arkbook_fill(&b);
    uint64_t t2 = SDL_GetTicks();
    int bad = arkbook_save(&b, out, NULL);
    arkfiles_done();
    if (bad) return 1;
    fprintf(stderr, "yw4: ark book: %d Arks in %d places on %d spreads (files %llu ms, lists %llu ms, pages %llu ms)\n", n, b.nentries, b.nspreads,
            (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t1), (unsigned long long)(SDL_GetTicks() - t2));
    return 0;
}
