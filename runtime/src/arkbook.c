/* The Ark Book's contents and its pages' drawing (arkbook.h). */
#include "arkbook.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_timer.h>

#include "arkfavs.h"
#include "arkfiles.h"
#include "book3d.h"
#include "romfs.h"

/* ---- what is on which page */
enum {  /* items the rules below name, by the game's IDs */
    ONE_CHANCE_ARK = 0x1bf3ce67, RAINBOW_ARK = 0x8570e3e9, PLATINUM_DOLL = 0x4fd645da, ONI_EGG_M = 0xa4c37006,
    FIVE_STAR_ARK = 0x02e8ff26, FIVE_STAR_COIN = 0x351616ba, HOLY_EXPORB = 0x599b3fa9, ONE_STAR_COIN = 0x2c0d27fb, ONI_COIN = 0x80b868f7,
    MEGA_EXPORB = 0x72b66c6a
};
static int rare(uint32_t id) {
    static const uint32_t ids[] = {ONE_CHANCE_ARK, FIVE_STAR_ARK, FIVE_STAR_COIN, HOLY_EXPORB, ONE_STAR_COIN, ONI_COIN,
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
    ArkIndex index = b->index;
    int pad = b->pad;
    memset(b, 0, sizeof *b);
    b->index = index, b->pad = pad;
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
        e->fav = (uint8_t)arkfavs_has(e->line.first);
    }
    qsort(b->entry, (size_t)b->nentries, sizeof *b->entry, by_place);
    for (int i = 0; i < b->nentries;) {
        int tab = tab_of(&b->entry[i].line.ark), end = i, parts;
        while (end < b->nentries && tab_of(&b->entry[end].line.ark) == tab) end++;
        parts = (end - i + ARKBOOK_PER_PAGE - 1) / ARKBOOK_PER_PAGE;
        for (int p = 1; p <= parts && b->nown < ARKBOOK_SPREADS / 2; p++, i += ARKBOOK_PER_PAGE, b->nown++)
            b->spread[b->nown] = (ArkSpread){tab, p, parts, i, end - i < ARKBOOK_PER_PAGE ? end - i : ARKBOOK_PER_PAGE, b->nown};
        i = end;
    }
    b->nspreads = b->nown;
    arkbook_arrange(b);
    arkbook_find(b);
}

void arkbook_arrange(ArkBook *b) {
    ArkSpread own[ARKBOOK_SPREADS];
    int from = arkbook_slot(b, 0), n = 0;
    memcpy(own, &b->spread[from < 0 ? 0 : from], (size_t)b->nown * sizeof *own);
    b->nfav = 0;
    for (int i = 0; i < b->nentries; i++)
        if (b->entry[i].fav) b->fav[b->nfav++] = i;
    int parts = (b->nfav + ARKBOOK_PER_PAGE - 1) / ARKBOOK_PER_PAGE, room = ARKBOOK_SPREADS - 1 - b->nown;
    if (parts < 1) parts = 1;  /* an empty one, which says how to fill it */
    if (parts > room) parts = room;
    for (int p = 0; p < parts; p++) {
        int left = b->nfav - p * ARKBOOK_PER_PAGE;
        b->spread[n++] = (ArkSpread){ARKTAB_FAVOURITES, p + 1, parts, p * ARKBOOK_PER_PAGE, left < ARKBOOK_PER_PAGE ? left : ARKBOOK_PER_PAGE, b->nown + p};
    }
    memcpy(&b->spread[n], own, (size_t)b->nown * sizeof *own), n += b->nown;
    b->spread[n++] = (ArkSpread){ARKTAB_SEARCH, 1, 1, 0, b->index.found.n, ARKBOOK_SEARCH_SLOT};
    b->nspreads = n;
}

int arkbook_slot(const ArkBook *b, int slot) {
    for (int i = 0; i < b->nspreads; i++)
        if (b->spread[i].slot == slot) return i;
    return -1;
}
int arkbook_at(const ArkBook *b, int spread, int place) {
    if (spread < 0 || spread >= b->nspreads || place < 0 || place >= b->spread[spread].n) return -1;
    const ArkSpread *s = &b->spread[spread];
    return s->tab == ARKTAB_SEARCH ? b->index.found.at[place] : s->tab == ARKTAB_FAVOURITES ? b->fav[s->first + place] : s->first + place;
}

static const char *const tiers[] = {"", "Guaranteed rare", "Gives more Arks", "High tier", "Ordinary"};
static const char *tier_label(const ArkEntry *e) { return tiers[e->tier]; }
static const char *entry_label(const ArkEntry *e) { return e->tier ? tiers[e->tier] : e->line.ark.name; }

void arkbook_find(ArkBook *b) {
    arkfind_run(&b->index.find, b->entry, b->nentries, tier_label, &b->index.found);
    int i = arkbook_slot(b, ARKBOOK_SEARCH_SLOT);
    if (i >= 0) b->spread[i].n = b->index.found.n;
    b->index.row = 0;
}

/* ---- the drawing */
enum {
    PAPER = 0xf8efdb, PAPER_DARK = 0xe2d3b2, INK = 0x33161a, RED = 0x82232a, RED_DEEP = 0x5d151b, RED_BRIGHT = 0xa3252e, GOLD = 0xd0a066,
    SLOT = 0xeadcbd, SLOT_EDGE = 0xdccba4, BROWN = 0x6b5a3e, LABEL = 0xa3352f, BLUE = 0x3a62a8, DIM = 0x75664d
};
enum { USE_Y = ARKBOOK_USE_Y };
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
static ArkPicture entry_picture(const ArkEntry *e, int *key, float across) {  /* across: pixels, the uncut picture (arkfiles.h) */
    const Ark *a = &e->line.ark;
    static const int color[] = {[ARKTIER_SURE] = ARKKEY_GOLD, [ARKTIER_ARKS] = ARKKEY_PURPLE, [ARKTIER_HIGH] = ARKKEY_RED, [ARKTIER_PLAIN] = ARKKEY_WHITE};
    *key = a->kind == ARK_YOKAI || a->kind == ARK_ITEMS;  /* an Ark seen whole, its head is what a small place shows */
    if (a->kind == ARK_YOKAI) return arkfiles_picture(ARKPIC_YOKAI, a->yokai, (uint32_t)across);
    if (a->kind == ARK_ITEMS) return arkfiles_picture(ARKPIC_KEY, (uint32_t)color[e->tier], e->top);
    if (a->kind == ARK_PRIZE) return arkfiles_picture(ARKPIC_ITEM, a->own, 0);
    for (int i = 0; i < a->nprizes; i++)  /* a tribe's Ark: it always gives the key it is named after */
        if (!strcmp(a->prize[i].name, a->name)) return arkfiles_picture(ARKPIC_ITEM, a->prize[i].id, 0);
    return arkfiles_picture(ARKPIC_TRIBE, a->tribe, 0);
}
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

static void percent(float p, char out[16]) {
    if (p > 0.9995f) snprintf(out, 16, "Always");
    else if (p < 0.01f) snprintf(out, 16, "Under 1%%");
    else snprintf(out, 16, "%d%%", (int)(p * 100 + 0.5f));
}

static void heart(const UiCanvas *c, float x, float y, float size, int on) {
    static const char d[] = "M12 21C5 15.5 2 12 2 8.2 2 5.2 4.3 3 7 3c2 0 3.9 1.2 5 3 1.1-1.8 3-3 5-3 2.7 0 5 2.2 5 5.2 0 3.8-3 7.3-10 12.8z";
    char s[260];
    if (on) snprintf(s, sizeof s, "<path d=\"%s\" fill=\"#000\"/>", d), ui_shape(c, s, x, y, size, size, 24, 0xe8365d);
    snprintf(s, sizeof s, "<path d=\"%s\" stroke=\"#000\" stroke-width=\"1.8\"/>", d), ui_shape(c, s, x, y, size, size, 24, on ? 0x7c1230 : 0x8a7a5e);
}

/* said: the chance of the prize that was searched for, on a tag ("": none) */
static void slot(const UiCanvas *c, const ArkEntry *e, float x, float y, float w, float h, int five, const char *said) {
    const Ark *a = &e->line.ark;
    ui_box(c, x, y, w, h, 12, SLOT, 2, SLOT_EDGE);
    int key;
    float bh = h - 35;
    ArkPicture p = entry_picture(e, &key, bh * 0.9f * 1.7f * c->s);  /* an Ark takes 1/1.7 of its picture's width */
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
    if (e->fav) heart(c, x + w - 28, y + h - 51, 21, 1);
    if (*said) {
        float tw = ui_text_w(UI_ROUNDED_800, 13.5f, said) + 13;
        ui_box(c, x + 6, y + 6, tw, 22, 7, 0xffd35c, 1.5f, 0xb9820f);
        ui_text_in(c, UI_ROUNDED_800, 13.5f, x + 6, y + 6, tw, 22, 1, said, 0x4a2c00);
    } else if (e->line.left > 1) {
        char t[24];
        snprintf(t, sizeof t, "%d left", e->line.left);
        ui_text(c, UI_GOTHIC_700, 12.5f, x + 8, y + 5, 17, t, BLUE);
    }
}

static void tab_title(const ArkSpread *s, char out[ARK_TRIBE_MAX]) {
    if (s->tab >= ARKTAB_TRIBE && s->tab < ARKTAB_SPECIAL) arks_tribe_name(s->tab - ARKTAB_TRIBE + 1, out);
    else snprintf(out, ARK_TRIBE_MAX, "%s", s->tab == ARKTAB_SPECIAL ? "Special" : s->tab == ARKTAB_GENERAL ? "General" : s->tab == ARKTAB_SEARCH ? "Search" : "Favourites");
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
static const char LENS[] = "<circle cx=\"10.5\" cy=\"10.5\" r=\"6.5\"/><path d=\"M15.5 15.5L21 21\"/>";
void arkbook_draw_tab(const UiCanvas *c, int tab, float x, float y, float size) {
    if (tab == ARKTAB_FAVOURITES) {
        heart(c, x + size * 0.06f, y + size * 0.06f, size * 0.88f, 1);
        return;
    }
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

static ArkPicture prize_picture(uint32_t id) {  /* 0 is the Yo-kai's own soul; the few items without a picture are souls too */
    ArkPicture p = id ? arkfiles_picture(ARKPIC_ITEM, id, 0) : (ArkPicture){0};
    return p.px ? p : arkfiles_picture(ARKPIC_SOUL, 0, 0);
}

static void two_lines(const UiCanvas *c, float x, float y, float w, const char *a, const char *b) {
    ui_text_in(c, UI_GOTHIC_700, 19, x, y, w, 30, 1, a, DIM), ui_text_in(c, UI_GOTHIC_700, 19, x, y + 30, w, 30, 1, b, DIM);
}

/* ---- the index: a field to type in, and under it things to pick, or what was found */
static const uint32_t popular[8] = {ONE_CHANCE_ARK, FIVE_STAR_ARK, FIVE_STAR_COIN, ONI_EGG_M, ONI_COIN, HOLY_EXPORB, MEGA_EXPORB, PLATINUM_DOLL};
static const char *const kinds[ARKKINDS] = {"All", "Yo-kai", "Tribe keys", "Special", "General"};
static const char *const orders[ARKBYS] = {"Best match", "Name", "Rank"};

const char *arkbook_item(const ArkBook *b, uint32_t id) {
    for (int i = 0; i < b->nentries; i++)
        for (int k = 0; k < b->entry[i].line.ark.nprizes; k++)
            if (b->entry[i].line.ark.prize[k].id == id) return b->entry[i].line.ark.prize[k].name;
    return "";
}
/* What an option is set to, and what it says on its tag in the field */
static int option(const ArkFind *f, int what) {
    return what == ARKOPT_KIND ? f->kind : what == ARKOPT_TRIBE ? f->tribe : what == ARKOPT_RANK ? f->rank : what == ARKOPT_BY ? f->by
         : what == ARKOPT_UNUSED ? f->unused : f->favs;
}
static int tag(const ArkFind *f, int what, char out[ARK_TRIBE_MAX]) {  /* 0: it is at its usual */
    int v = option(f, what);
    if (!v || what == ARKOPT_BY) return 0;
    if (what == ARKOPT_TRIBE) arks_tribe_name(v, out);
    else if (what == ARKOPT_RANK) snprintf(out, ARK_TRIBE_MAX, "Rank %c", "EDCBAS"[v - 1]);
    else snprintf(out, ARK_TRIBE_MAX, "%s", what == ARKOPT_KIND ? kinds[v] : what == ARKOPT_UNUSED ? "Not used" : "Favourites");
    return 1;
}

int arkbook_spots(const ArkBook *b, ArkSpot out[ARKBOOK_SPOTS]) {
    const ArkIndex *x = &b->index;
    const ArkFind *f = &x->find;
    int n = 0;
#define SPOT(...) do { if (n < ARKBOOK_SPOTS) out[n++] = (ArkSpot){__VA_ARGS__}; } while (0)
    if (x->note) {
        const float l = 58, w = 534;
        for (int i = 0; i < ARKKINDS; i++) SPOT(l + (float)i * 108.2f, 144, 101.2f, 42, ARKSPOT_OPTION, ARKOPT_KIND * 16 + i);
        for (int i = 0; i < 7; i++) SPOT(l + (float)i * 77.3f, 222, 70.3f, 42, ARKSPOT_OPTION, ARKOPT_TRIBE * 16 + i);
        for (int i = 0; i < 7; i++) SPOT(l + (float)i * 77.3f, 300, 70.3f, 42, ARKSPOT_OPTION, ARKOPT_RANK * 16 + (i ? 7 - i : 0));  /* the highest first */
        for (int i = 0; i < ARKBYS; i++) SPOT(l + (float)i * 180.3f, 378, 173.3f, 42, ARKSPOT_OPTION, ARKOPT_BY * 16 + i);
        for (int i = 0; i < 2; i++) SPOT(l + (float)i * (w / 2 + 3.5f), 434, w / 2 - 3.5f, 42, ARKSPOT_OPTION, (ARKOPT_UNUSED + i) * 16 + 1);
        return n;
    }
    SPOT(22, 14, 578, 54, ARKSPOT_FIELD, 0);
    char t[ARK_TRIBE_MAX];
    float at = 69;
    for (int i = 0; i <= ARKOPT_FAVS; i++) {
        if (!tag(f, i, t)) continue;
        float w = 30 + (i == ARKOPT_TRIBE ? 26 : 0) + ui_text_w(UI_GOTHIC_700, 15.5f, t);
        SPOT(at, 24, w, 34, ARKSPOT_TAG, i);
        at += w + 7;
    }
    if (arkfind_empty(f)) {
        int k = 0;
        for (int i = 0; i < 8; i++) {
            if (!*arkbook_item(b, popular[i])) continue;
            SPOT(22 + (float)(k & 1) * 293, 108 + (float)(k >> 1) * 58, 285, 50, ARKSPOT_PRIZE, (int)popular[i]);
            k++;
        }
        for (int i = 0; i < 6; i++) SPOT(22 + (float)i * 97.67f, 372, 89.67f, 72, ARKSPOT_TRIBE, i + 1);
        for (int i = 1; i < ARKKINDS; i++) SPOT(22 + (float)(i - 1) * 146.5f, 484, 138.5f, 44, ARKSPOT_KIND, i);
        return n;
    }
    float clear = ui_text_w(UI_GOTHIC_700, 15, "Clear") + 22, filter = ui_text_w(UI_GOTHIC_700, 15, "Filter and sort") + 46;
    SPOT(592 - clear, 26, clear, 30, ARKSPOT_CLEAR, 0);
    SPOT(600 - filter, 74, filter, 28, ARKSPOT_FILTER, 0);
    for (int i = x->row * 4; i < x->found.n && i < (x->row + ARKBOOK_ROWS) * 4; i++)
        SPOT(22 + (float)(i % 4) * 143.25f, 108 + (float)(i / 4 - x->row) * 110.5f, 136.25f, 104, ARKSPOT_PLACE, i);
#undef SPOT
    return n;
}

static float text_at(const ArkSpot *s, int n) {  /* where the field's text begins: after its tags */
    float at = 69;
    for (int i = 0; i < n; i++)
        if (s[i].kind == ARKSPOT_TAG) at = s[i].x + s[i].w + 8;
    return at;
}
int arkbook_caret(const ArkBook *b, float x) {
    ArkSpot s[ARKBOOK_SPOTS];
    const char *t = b->index.find.text;
    char head[ARKFIND_TEXT];
    float at = text_at(s, arkbook_spots(b, s)), best = 1e9f;
    int to = 0;
    for (int i = 0;; i++) {
        if (((unsigned char)t[i] & 0xc0) == 0x80) continue;  /* inside a letter */
        snprintf(head, sizeof head, "%.*s", i, t);
        float far = fabsf(at + ui_text_w(UI_GOTHIC_700, 21, head) - x);
        if (far < best) best = far, to = i;
        if (!t[i]) return to;
    }
}

static void option_box(const UiCanvas *c, const ArkSpot *s, const ArkFind *f) {
    int what = s->a >> 4, v = s->a & 15, on = option(f, what) == v;
    ui_box(c, s->x, s->y, s->w, s->h, 8, on ? RED : 0xf1e6cb, 0, 0);
    uint32_t ink = on ? 0xfff3df : INK;
    ArkPicture p = v && what == ARKOPT_TRIBE ? arkfiles_picture(ARKPIC_TRIBE, (uint32_t)v, 0) : v && what == ARKOPT_RANK ? arkfiles_picture(ARKPIC_RANK, (uint32_t)v, 0) : (ArkPicture){0};
    if (p.px) picture(c, p, s->x + s->w / 2 - 14, s->y + 7, 28, 28);
    else ui_text_in(c, UI_GOTHIC_700, 15.5f, s->x, s->y, s->w, s->h, 1, what == ARKOPT_KIND ? kinds[v] : what == ARKOPT_BY ? orders[v]
                    : what == ARKOPT_UNUSED ? "Hide used Arks" : what == ARKOPT_FAVS ? "Favourites only" : "All", ink);
}

static void draw_field(const UiCanvas *c, const ArkIndex *x, float at, float end, float before) {  /* before: the cursor is there, in front of a tag */
    const ArkFind *f = &x->find;
    ui_box(c, 22, 14, 578, 54, 10, 0xfffaf0, 2.5f, x->typing ? RED_BRIGHT : 0xb98f5a);
    if (before > 0) ui_rect(c, before - 4.75f, 28, 2.5f, 26, RED_BRIGHT, 1);
    ui_icon(c, LENS, 35, 28.5f, 25, 2.6f, RED_DEEP);
    if (!f->text[0]) {
        if (at < 70) ui_text_in(c, UI_GOTHIC_500, 21, at + 5, 14, 400, 54, 0, "A Yo-kai, a tribe or a prize", 0x9c8a6b);
        if (x->typing && before <= 0) ui_rect(c, at - 1, 28, 2.5f, 26, RED_BRIGHT, 1);
        return;
    }
    /* as much of the text as fits, the cursor in it */
    char t[ARKFIND_TEXT], head[ARKFIND_TEXT];
    const char *s = f->text;
    int cursor = x->cursor < (int)strlen(s) ? x->cursor : (int)strlen(s);
    for (;;) {
        snprintf(head, sizeof head, "%.*s", cursor - (int)(s - f->text), s);
        if (ui_text_w(UI_GOTHIC_700, 21, head) <= end - at || s >= f->text + cursor) break;
        s++;
        while (((unsigned char)*s & 0xc0) == 0x80) s++;
    }
    snprintf(t, sizeof t, "%s", s);
    for (size_t n = strlen(t); n && ui_text_w(UI_GOTHIC_700, 21, t) > end - at + 4;) {
        n--;
        while (n && ((unsigned char)t[n] & 0xc0) == 0x80) n--;
        t[n] = 0;
    }
    ui_text_in(c, UI_GOTHIC_700, 21, at, 14, 0, 54, 0, t, INK);
    if (x->typing && before <= 0) ui_rect(c, at + (head[0] ? ui_text_w(UI_GOTHIC_700, 21, head) + 1 : -2.5f), 28, 2.5f, 26, RED_BRIGHT, 1);
}

static void draw_index(const UiCanvas *c, const ArkBook *b) {
    const ArkIndex *x = &b->index;
    const ArkFind *f = &x->find;
    ArkBook const *const book = b;
    ArkSpot s[ARKBOOK_SPOTS];
    ArkIndex flat = *x;  /* what the note lies on is drawn too */
    flat.note = 0;
    static _Thread_local ArkBook under;  /* (large) */
    if (x->note) under = *b, under.index = flat, b = &under;
    int n = arkbook_spots(b, s), empty = arkfind_empty(f);
    float at = text_at(s, n);
    char t[96];
    float before = 0;
    for (int i = n - 1, k = x->typing ? x->back : 0; i >= 0 && k; i--)
        if (s[i].kind == ARKSPOT_TAG && !--k) before = s[i].x;
    draw_field(c, x, at, empty ? 585 : 518, before);
    if (empty) {
        ui_text(c, UI_GOTHIC_700, 16, 22, 81, 22, "Popular prizes", LABEL);
        ui_text(c, UI_GOTHIC_700, 16, 22, 345, 22, "Tribes", LABEL);
        ui_text(c, UI_GOTHIC_700, 16, 22, 457, 22, "Kinds of Ark", LABEL);
    } else {
        int all = x->found.n && x->found.prizes == x->found.n;
        snprintf(t, sizeof t, "%d", x->found.n);
        ui_text_in(c, UI_ROUNDED_800, 19, 24, 70, 0, 34, 0, t, INK);
        ui_text_in(c, UI_GOTHIC_500, 16.5f, 32 + ui_text_w(UI_ROUNDED_800, 19, t), 70, 0, 34, 0, all ? x->found.n == 1 ? "Ark can give this" : "Arks can give this" : x->found.n == 1 ? "Ark" : "Arks", BROWN);
        if (!x->found.n) two_lines(c, 22, 200, 578, "No Ark matches that.", "Try a shorter word, or clear the filters.");
        int rows = (x->found.n + 3) / 4;
        if (rows > ARKBOOK_ROWS) {
            ui_box(c, 600, 108, 6, 436, 3, SLOT_EDGE, 0, 0);
            ui_box(c, 600, 108 + 436 * (float)x->row / (float)rows, 6, 436 * (float)ARKBOOK_ROWS / (float)rows, 3, RED_BRIGHT, 0, 0);
        }
    }
    for (int i = 0; i < n; i++) {
        const ArkSpot *p = &s[i];
        if (p->kind == ARKSPOT_CLEAR) {
            ui_box(c, p->x, p->y, p->w, p->h, 9, SLOT, 0, 0);
            ui_text_in(c, UI_GOTHIC_700, 15, p->x, p->y, p->w, p->h, 1, "Clear", RED_DEEP);
        } else if (p->kind == ARKSPOT_FILTER) {
            ui_box(c, p->x, p->y, p->w, p->h, 9, SLOT, 2, SLOT_EDGE);
            ui_icon(c, "<path d=\"M4 7h9M19 7h1M4 17h1M11 17h9\"/><circle cx=\"16\" cy=\"7\" r=\"3\"/><circle cx=\"8\" cy=\"17\" r=\"3\"/>",
                    p->x + 11, p->y + 5, 18, 2.4f, RED_DEEP);
            ui_text_in(c, UI_GOTHIC_700, 15, p->x + 35, p->y, 0, p->h, 0, "Filter and sort", RED_DEEP);
        } else if (p->kind == ARKSPOT_TAG) {
            tag(f, p->a, t);
            ui_box(c, p->x, p->y, p->w, p->h, 8, RED, 0, 0);
            float tx = p->x + 9;
            if (p->a == ARKOPT_TRIBE) picture(c, arkfiles_picture(ARKPIC_TRIBE, (uint32_t)f->tribe, 0), tx, p->y + 7, 20, 20), tx += 26;
            ui_text_in(c, UI_GOTHIC_700, 15.5f, tx, p->y, 0, p->h, 0, t, 0xfff3df);
            ui_shape(c, "<path d=\"M2 2L9 9M9 2L2 9\" stroke=\"#000\" stroke-width=\"1.8\"/>", p->x + p->w - 16, p->y + 12, 10, 10, 11, 0xe0b9a8);
        } else if (p->kind == ARKSPOT_PRIZE) {
            ui_box(c, p->x, p->y, p->w, p->h, 10, SLOT, 2, SLOT_EDGE);
            picture(c, arkfiles_picture(ARKPIC_ITEM, (uint32_t)p->a, 0), p->x + 13, p->y + 5, 40, 40);
            float px = 17;
            const char *name = arkbook_item(book, (uint32_t)p->a);
            while (px > 11 && ui_text_w(UI_GOTHIC_700, px, name) > p->w - 75) px -= 0.5f;
            ui_text_in(c, UI_GOTHIC_700, px, p->x + 65, p->y, 0, p->h, 0, name, INK);
        } else if (p->kind == ARKSPOT_TRIBE) {
            ui_box(c, p->x, p->y, p->w, p->h, 10, SLOT, 2, SLOT_EDGE);
            picture(c, arkfiles_picture(ARKPIC_TRIBE, (uint32_t)p->a, 0), p->x + p->w / 2 - 19, p->y + 7, 38, 38);
            arks_tribe_name(p->a, t);
            float px = 13.5f;
            while (px > 9 && ui_text_w(UI_GOTHIC_700, px, t) > p->w - 8) px -= 0.5f;
            ui_text_in(c, UI_GOTHIC_700, px, p->x, p->y + 46, p->w, 20, 1, t, INK);
        } else if (p->kind == ARKSPOT_KIND) {
            ui_box(c, p->x, p->y, p->w, p->h, 10, SLOT, 2, SLOT_EDGE);
            ui_text_in(c, UI_GOTHIC_700, 16, p->x, p->y, p->w, p->h, 1, kinds[p->a], INK);
        } else if (p->kind == ARKSPOT_PLACE) {
            int e = x->found.at[p->a], z = x->found.prize[e];
            char said[16] = "";
            if (z >= 0) percent(book->entry[e].line.ark.prize[z].chance, said);
            slot(c, &book->entry[e], p->x, p->y, p->w, p->h, 0, said);
        }
    }
    if (!x->note) return;
    ui_shadow(c, 42, 112, 566, 380, 4, 26, 0x2a1a00, 0.5f);
    ui_box(c, 42, 104, 566, 392, 4, 0xfffdf6, 1, 0xcdb98c);
    ui_box_alpha(c, 265, 91, 120, 27, 1, 0xe7b9a5, 0.75f);  /* a strip of tape */
    static const char *const head[4] = {"Kind", "Tribe", "Rank", "Sort by"};
    for (int i = 0; i < 4; i++) ui_text(c, UI_GOTHIC_700, 15, 58, 120 + 78 * (float)i, 20, head[i], LABEL);
    n = arkbook_spots(book, s);
    for (int i = 0; i < n; i++) option_box(c, &s[i], f);
}

void arkbook_draw_left(const UiCanvas *c, const ArkBook *b, int spread) {
    paper(c, 1);
    if (spread < 0 || spread >= b->nspreads) return;
    const ArkSpread *s = &b->spread[spread];
    if (s->tab == ARKTAB_SEARCH) {
        draw_index(c, b);
        return;
    }
    char t[64], title[ARK_TRIBE_MAX];
    tab_title(s, title);
    arkbook_draw_tab(c, s->tab, 22, 12, 40);
    ui_text(c, UI_ROUNDED_800, 29, 74, 14, 38, title, INK);
    if (s->parts > 1) snprintf(t, sizeof t, "Page %d of %d", s->part, s->parts);
    else snprintf(t, sizeof t, s->n == 1 ? "%d Ark" : "%d Arks", s->n);
    ui_text_in(c, UI_GOTHIC_700, 17, 300, 16, 300, 34, 2, t, DIM);
    ui_rect(c, 22, 57, 578, 3, RED_DEEP, 1);
    int cols = s->n > 16 ? 5 : 4;
    for (int i = 0; i < s->n; i++) {
        float r[4];
        arkbook_place(cols, i, r);
        slot(c, &b->entry[arkbook_at(b, spread, i)], r[0], r[1], r[2], r[3], cols == 5, "");
    }
    if (!s->n) two_lines(c, 22, 200, 578, "No favourites yet.", "The heart next to an Ark's name keeps it here.");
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

static void name_size(const ArkEntry *e, const char **name, float *px, float *w) {
    *name = e->line.ark.kind == ARK_ITEMS ? "General Ark" : e->line.ark.name, *px = 30;
    while (*px > 15 && ui_text_w(UI_ROUNDED_800, *px, *name) > 222) *px -= 1;
    *w = ui_text_w(UI_ROUNDED_800, *px, *name);
}
void arkbook_heart(const ArkEntry *e, float r[4]) {
    const char *name;
    float px, w;
    name_size(e, &name, &px, &w);
    r[0] = 145 + (w - 40) / 2 + 8, r[1] = 427, r[2] = r[3] = 32;
}
static void emblem(const UiCanvas *c, float cx, float y, float k, uint32_t line, uint32_t back);
static const char *button_word(int index) { return index ? "Close search" : "Search"; }
static float button_key(const ArkBook *b, int index) { return index && !b->pad ? 38 : 28; }  /* as wide as its key */
void arkbook_button(const ArkBook *b, int index, float r[4]) {
    r[2] = 55 + ui_text_w(UI_GOTHIC_700, 16, button_word(index)) + button_key(b, index), r[3] = 36, r[0] = 602 - r[2], r[1] = 18;
}
static void draw_button(const UiCanvas *c, const ArkBook *b, int index) {
    float r[4], kw = button_key(b, index);
    arkbook_button(b, index, r);
    ui_box(c, r[0], r[1], r[2], r[3], 18, RED_DEEP, 0, 0);
    ui_icon(c, LENS, r[0] + 13, r[1] + 8, 20, 2.8f, 0xfff3df);
    ui_text_in(c, UI_GOTHIC_700, 16, r[0] + 40, r[1], 0, r[3], 0, button_word(index), 0xfff3df);
    float kx = r[0] + r[2] - kw - 6, ky = r[1] + 6;
    ui_box(c, kx, ky, kw, 24, 12, 0xfff3df, 0, 0);
    if (b->pad == 2)  /* a controller's button opens it and closes it: triangle, Y */
        ui_icon(c, "<path d=\"M12 4L20.5 19H3.5Z\"/>", kx + kw / 2 - 8, ky + 4, 16, 3, RED_DEEP);
    else ui_text_in(c, UI_GOTHIC_700, 14, kx, ky, kw, 24, 1, b->pad ? "Y" : index ? "Esc" : "F", RED_DEEP);
}
void arkbook_draw_right(const UiCanvas *c, const ArkBook *b, int spread, int place) {
    paper(c, 0);
    if (spread < 0) return;
    int entry = arkbook_at(b, spread, place), search = b->spread[spread].tab == ARKTAB_SEARCH;
    draw_button(c, b, search);
    if (entry < 0) {
        emblem(c, 311, 90, 0.72f, 0xb5625a, PAPER);
        if (search && arkfind_empty(&b->index.find)) two_lines(c, 0, 400, ARKBOOK_PAGE_W, "Type a name, or pick something", "on the left.");
        return;
    }
    const ArkEntry *e = &b->entry[entry];
    const Ark *a = &e->line.ark;
    char t[96], pct[16];
    halo(c, 145, 197, 131);
    int key;
    ArkPicture p = entry_picture(e, &key, 372 * c->s);
    if (key) picture(c, p, 17, 39, 256, 372);
    else picture(c, p, 40, 92, 210, 210);
    const char *name;
    float px, nw, hr[4];
    name_size(e, &name, &px, &nw), arkbook_heart(e, hr);
    ui_text_in(c, UI_ROUNDED_800, px, hr[0] - 8 - nw, 424, 0, 38, 0, name, INK);
    heart(c, hr[0], hr[1], 32, e->fav);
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
    float y = 68;
    int hit = search ? b->index.found.prize[entry] : -1;
    if (hit >= 0) {  /* what was looked for, before all else */
        top = &a->prize[hit];
        percent(top->chance, pct);
        gold_card(c, y, prize_picture(top->id), "You searched for", top->name, pct);
        y += 74;
    } else if (a->first_time[0]) {  /* the item the toy is: once in a save */
        gold_card(c, y, prize_picture(a->own), "The first time", a->first_time, "");
        y += 74, top = NULL;
    } else if (top) {
        snprintf(t, sizeof t, top->id ? "%s" : "%s's Soul", top->id ? top->name : a->name);
        percent(top->chance, pct);
        gold_card(c, y, prize_picture(top->id), always(top) ? "Guaranteed" : "Rarest drop", t, always(top) ? "" : pct);
        y += 74;
    }
    /* Every one of them. A list while its rows stay tall enough to read, which is up to 11 prizes; with more, the ones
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
    float room = USE_Y - 6 - y - 24 * (float)heads, row = n ? fminf(35, floorf(room / (float)n)) : 35, size = fminf(16.5f, row * 0.62f);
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
                ui_text(c, UI_GOTHIC_700, npx, x + name_x, at, row - 1, z->id ? z->name : "Its soul", INK);
            }
            percent(a->prize[order[j]].chance, pct);
            ui_text_in(c, UI_GOTHIC_700, shared ? 16 : size, 510, y, 92, row - 1, 2, pct, BROWN);
            y += row * (float)((run[j] + 1) / 2) + (shared ? 2 : 0);
            ui_rect(c, 290, y - 1, 312, 1, SLOT_EDGE, 1);
            y += shared ? 1 : 0;
        }
    }
    ui_box(c, 290, USE_Y, 312, 48, 13, e->line.left ? RED_BRIGHT : 0xb9a98a, 0, 0);
    ui_text_in(c, UI_ROUNDED_800, 21, 290, USE_Y, 312, 48, 1, e->line.left ? "Use this Ark" : a->daily ? "Ready again tomorrow" : "Already used", 0xffffff);
}

/* ---- the covers: plain red board with flat gold lines, as the series' own books of medals look; the signs are ours */
static const char *const signs[12] = {
    "M0 0H12V4H4V12H0Z", "M0 12V0H4V8H12V12Z", "M6 0L12 12H0Z", "M0 0H12L6 12Z", "M6 2a4 4 0 1 0 .01 0Z", "M0 0H4V12H0ZM7 0H11V12H7Z",
    "M0 0H12V12H8V4H4V12H0Z", "M0 0H12V4H8V12H4V4H0Z", "M4 0H8V4H12V8H8V12H4V8H0V4H4Z", "M0 5H12V8H0Z", "M0 0H12V4H0ZM0 8H12V12H0Z",
    "M6 0L12 6L6 12L0 6Z"};
static void sign(const UiCanvas *c, int i, float x, float y, float size, uint32_t rgb) {
    char d[160];
    snprintf(d, sizeof d, "<path d=\"%s\" fill=\"#000\"/>", signs[i]);
    ui_shape(c, d, x, y, size, size, 12, rgb);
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

/* An Ark in one double line: its box is 240 x 420 times k, its middle at cx. back: what it is drawn on */
static void emblem(const UiCanvas *c, float cx, float y, float k, uint32_t line, uint32_t back) {
    static const char out[] = "M95 363L145 363L145 333L175 333L175 304L145 304L145 240L170 240L209 201L209 119L170 80L70 80L31 119L31 201L70 240"
                              "L95 240L95 274L79 274L79 304L95 304Z";
    char d[1200];
    float x = cx - 120 * k, w = 240 * k, h = 420 * k;
    snprintf(d, sizeof d, "<path d=\"%s\" stroke=\"#000\" stroke-width=\"15\"/>", out);
    ui_shape(c, d, x, y, w, h, 240, line);
    snprintf(d, sizeof d, "<path d=\"%s\" stroke=\"#000\" stroke-width=\"10.4\"/>", out);
    ui_shape(c, d, x, y, w, h, 240, back);
    ui_shape(c, "<path d=\"M61 133L86 108L154 108L179 133L179 187L154 212L86 212L61 187Z\" stroke=\"#000\" stroke-width=\"2.6\"/>"
                "<circle cx=\"120\" cy=\"55\" r=\"18.2\" stroke=\"#000\" stroke-width=\"2.6\"/>"
                "<circle cx=\"120\" cy=\"55\" r=\"10.6\" stroke=\"#000\" stroke-width=\"2.6\"/>", x, y, w, h, 240, line);
    star(c, cx, y + 162 * k, 36.5f * k, 0.44f, line);
    static const float mark[4][2] = {{4, 80}, {11, 102}, {3, 124}, {4, 146}};
    for (int i = 0; i < 4; i++) sign(c, (int)mark[i][0], x + 111 * k, y + (160 + mark[i][1] * 1.14f) * k, 18 * k, line);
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
        for (int i = 0; i < 14; i++) sign(c, row[i], ox + 180 + 23 * (float)i, y + 12, 18, GOLD);
    }
    static const float at[6][2] = {{200, 160}, {150, 300}, {200, 440}, {476, 160}, {526, 300}, {476, 440}};
    for (int t = 0; t < 6; t++) stamped(c, t + 1, ox + at[t][0], oy + at[t][1], 30);
    emblem(c, ox + 338, oy + 258 - 160, 1, GOLD, RED);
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

void arkbook_draw_tabs(const UiCanvas *c) {
    for (int i = 0; i < 2 * BOOK_NTABS; i++) {
        int t = i / 2, on = i & 1;
        float x = 2 + (float)on * BOOK_TAB_W, y = 3 + BOOK_TAB_H * (float)t;
        char name[ARK_TRIBE_MAX];
        if (t >= ARKTAB_TRIBE && t < ARKTAB_SPECIAL) arks_tribe_name(t - ARKTAB_TRIBE + 1, name);
        else snprintf(name, sizeof name, "%s", t == ARKTAB_FAVOURITES ? "Favourites" : t == ARKTAB_SPECIAL ? "Special" : "General");
        ui_box(c, x, y, BOOK_TAB_W - 4, 50, 14, on ? 0xf6ecd6 : 0x6a1a21, 2, on ? 0xd0a066 : 0x8f3a3f);
        arkbook_draw_tab(c, t, x + 14, y + 10, 30);
        ui_text_in(c, UI_GOTHIC_700, 16, x + 54, y, 104, 50, 0, name, on ? 0x3a1216 : 0xf0d9c0);
    }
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
    b = *now, b.pad = 0;
    for (int i = 0; i < b.nentries; i++) b.entry[i].line.left = b.entry[i].line.count, b.entry[i].line.ark.used = b.entry[i].fav = 0;
    arkbook_arrange(&b);
    const float s = 1.6f;  /* the book at 2560 x 1080; drawn again sharper when it lies open on a larger screen */
    char part[1024];
    snprintf(part, sizeof part, "%s.part", out);
    FILE *f = fopen(part, "wb");
    if (!f) return fprintf(stderr, "yw4: ark book: cannot write %s\n", part), 1;
    uint32_t head[5] = {ARKBOOK_MAGIC, ARKBOOK_FORMAT, (uint32_t)(2 * b.nown + 5), (uint32_t)b.nown, arkbook_print(&b) ^ arkfiles_pictures_print()};
    int bad = fwrite(head, sizeof head, 1, f) != 1;
    for (int i = 0; i < 2 * b.nown + 5 && !bad; i++) {
        UiCanvas c;
        int number = i < 2 * b.nown ? i : BOOK_COVER + i - 2 * b.nown, cover = number >= BOOK_COVER && number != BOOK_BLANK;
        if (!(number == BOOK_TABS ? canvas(&c, 2 * BOOK_TAB_W, BOOK_NTABS * BOOK_TAB_H, s)
                                  : canvas(&c, cover ? ARKBOOK_COVER_W : ARKBOOK_PAGE_W, cover ? ARKBOOK_COVER_H : ARKBOOK_PAGE_H, s))) { bad = 1; break; }
        if (number == BOOK_COVER) arkbook_draw_cover(&c);
        else if (number == BOOK_LINING) arkbook_draw_lining(&c);
        else if (number == BOOK_BOARD) arkbook_draw_board(&c);
        else if (number == BOOK_TABS) arkbook_draw_tabs(&c);
        else if (number == BOOK_BLANK) arkbook_draw_right(&c, &b, -1, 0);
        else if (i & 1) arkbook_draw_right(&c, &b, arkbook_slot(&b, i / 2), 0);
        else arkbook_draw_left(&c, &b, arkbook_slot(&b, i / 2));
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
    fprintf(stderr, "yw4: ark book: %d Arks in %d places on %d spreads (files %llu ms, lists %llu ms, pages %llu ms)\n", n, b.nentries, b.nown,
            (unsigned long long)(t1 - t0), (unsigned long long)(t2 - t1), (unsigned long long)(SDL_GetTicks() - t2));
    return 0;
}
