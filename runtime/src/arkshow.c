/* The Ark Book in the game (arkshow.h). */
#include "arkshow.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_timer.h>

#include "arkfiles.h"
#include "book3d.h"
#include "host.h"

enum { OPENING = 2300, CLOSING = 1500 };  /* ms */
enum { TABS = ARKTAB_GENERAL + 1, TAB_PX = 96 };

static HostLock lock = HOST_LOCK_INIT;
static HostCond wake = HOST_COND_INIT;
/* under lock */
static struct {
    int on, closing, shut;      /* shut: closed, not told yet */
    uint32_t send;
    uint64_t since;             /* when it began to open or close */
    int from, to;               /* turning, if they differ */
    uint64_t turned;
    int place[ARKBOOK_SPREADS]; /* the picked Ark of each spread: what its right page shows */
    uint32_t list;              /* arks_changes the book was filled at */
} st;
static ArkBook book;
static uint32_t changes;

/* A page waiting to go to the card */
typedef struct {
    uint8_t *px;
    int w, h;
} Waiting;
static Waiting waiting[BOOK_TEX];
static uint8_t want[BOOK_TEX];       /* pages the painter should draw: 1 when it has time, 2 now */
static uint32_t asked[BOOK_TEX];     /* goes up with each change, so an outdated drawing isn't shown */
static float scale = 1.6f;           /* pixels a unit in this window */
static struct { uint8_t *px; int w, h; } tab_px[TABS];
static int painter;                  /* 1: the thread runs */
static int uploaded[BOOK_TEX];       /* pictures the card has */

uint32_t arkshow_changes(void) { return __atomic_load_n(&changes, __ATOMIC_ACQUIRE); }
static void changed(void) { __atomic_add_fetch(&changes, 1, __ATOMIC_RELEASE); }
static uint64_t now_ms(void) { return SDL_GetTicks(); }

void arkshow_fit(float w, float h, float *s, float *x, float *y) {
    *s = fminf(w / 1600, h / 675);
    *x = floorf((w - 1600 * *s) / 2), *y = floorf((h - 675 * *s) / 2);
}

/* ---- the painter: the made pages first, then what is asked for */

static uint32_t mix_in(uint32_t h, const void *p, size_t n) {
    for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 16777619u;
    return h;
}
/* What is in the book, without what was used: the made pages fit only the same one (other mods, other names) */
uint32_t arkbook_print(const ArkBook *b) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < b->nentries; i++) {
        const ArkEntry *e = &b->entry[i];
        const Ark *a = &e->line.ark;
        h = mix_in(h, a->name, strlen(a->name) + 1), h = mix_in(h, &e->tier, 1), h = mix_in(h, &e->line.count, sizeof e->line.count);
        for (int k = 0; k < a->nprizes; k++)
            h = mix_in(h, &a->prize[k].id, 4), h = mix_in(h, a->prize[k].name, strlen(a->prize[k].name) + 1);
    }
    return h;
}

static int take_made_pages(const ArkBook *b) {
    const char *path = getenv("YW4_ARK_BOOK");
    FILE *f = fopen(path && *path ? path : "work/arkbook/pages.bin", "rb");
    uint32_t head[5];
    if (!f) return 0;
    int got = 0;
    if (fread(head, sizeof head, 1, f) == 1 && head[0] == ARKBOOK_MAGIC && head[1] == ARKBOOK_FORMAT && head[4] == arkbook_print(b))
        for (uint32_t i = 0; i < head[2]; i++) {
            uint32_t at[3];
            if (fread(at, sizeof at, 1, f) != 1 || at[0] >= BOOK_TEX || !at[1] || !at[2] || at[1] > 4096 || at[2] > 4096) break;
            size_t n = (size_t)at[1] * at[2] * 4;
            uint8_t *px = malloc(n);
            if (!px || fread(px, 1, n, f) != n) {
                free(px);
                break;
            }
            host_lock(&lock);
            free(waiting[at[0]].px);
            waiting[at[0]] = (Waiting){px, (int)at[1], (int)at[2]};
            host_unlock(&lock);
            got++;
        }
    fclose(f);
    return got;
}

static uint8_t *canvas(UiCanvas *c, int w, int h, float s) {
    *c = (UiCanvas){NULL, (int)((float)w * s + 0.5f), (int)((float)h * s + 0.5f), s, 0, 0};
    return c->px = calloc((size_t)c->w * (size_t)c->h, 4);
}

static void paint(void *arg) {
    (void)arg;
    static ArkBook b;  /* this thread's copy */
    host_lock(&lock);
    b = book;
    host_unlock(&lock);
    uint64_t t0 = now_ms();
    int made = take_made_pages(&b);
    if (!made) {
        host_lock(&lock);
        for (int i = 0; i < 2 * b.nspreads; i++)
            if (!want[i]) want[i] = 1;
        want[BOOK_COVER] = want[BOOK_LINING] = want[BOOK_BOARD] = want[BOOK_BLANK] = 2;
        host_unlock(&lock);
    }
    uint64_t t1 = now_ms();
    arkfiles_open();
    for (int t = ARKTAB_TRIBE; t < TABS; t++) {
        UiCanvas c;
        if (!canvas(&c, TAB_PX, TAB_PX, 1)) continue;
        arkbook_draw_tab(&c, t, 0, 0, TAB_PX);
        host_lock(&lock);
        tab_px[t].w = c.w, tab_px[t].h = c.h;
        __atomic_store_n(&tab_px[t].px, c.px, __ATOMIC_RELEASE);
        host_unlock(&lock);
    }
    changed();
    fprintf(stderr, "yw4: ark book: %d made pages in %llu ms, the pictures' files in %llu ms\n", made, (unsigned long long)(t1 - t0),
            (unsigned long long)(now_ms() - t1));
    for (;;) {
        int n = -1, entry = -1, sharp;
        float s = scale;
        uint32_t ask = 0;
        host_lock(&lock);
        while (n < 0) {
            for (int p = 2; p >= 1 && n < 0; p--)
                for (int i = 0; i < BOOK_TEX && n < 0; i++)
                    if (want[i] == p) n = i;
            if (n < 0) host_cond_wait(&wake, &lock, -1);
        }
        sharp = want[n] == 2, want[n] = 0, ask = asked[n], b = book;
        if (n < 2 * b.nspreads && n & 1) entry = b.spread[n / 2].first + st.place[n / 2];
        s = sharp ? scale : fminf(scale, 1.6f);
        host_unlock(&lock);
        UiCanvas c;
        int cover = n >= BOOK_COVER && n != BOOK_BLANK;
        if (!canvas(&c, cover ? ARKBOOK_COVER_W : ARKBOOK_PAGE_W, cover ? ARKBOOK_COVER_H : ARKBOOK_PAGE_H, s)) continue;
        if (n == BOOK_COVER) arkbook_draw_cover(&c);
        else if (n == BOOK_LINING) arkbook_draw_lining(&c);
        else if (n == BOOK_BOARD) arkbook_draw_board(&c);
        else if (n == BOOK_BLANK || n & 1) arkbook_draw_right(&c, &b, n == BOOK_BLANK ? -1 : entry);
        else arkbook_draw_left(&c, &b, n / 2, -1);
        host_lock(&lock);
        if (ask == asked[n] || !waiting[n].px) {
            free(waiting[n].px);
            waiting[n] = (Waiting){c.px, c.w, c.h}, c.px = NULL;
        }
        host_unlock(&lock);
        free(c.px);
    }
}

static void ask_for(int n) {  /* under lock */
    want[n] = 2, asked[n]++;
    host_cond_signal(&wake);
}
static void ask_spread(int i) { ask_for(2 * i + 1), ask_for(2 * i); }

/* ---- where things are. Under lock. */
static int turning(uint64_t now) { return st.from != st.to && (float)(now - st.turned) < book3d_turn_ms(st.from, st.to); }
static void settle(uint64_t now) {
    if (st.from != st.to && !turning(now)) st.from = st.to, changed();
}
static float openness(uint64_t now) {
    float t = (float)(now - st.since);
    return st.closing ? fmaxf(0, 1 - t / CLOSING) : fminf(1, t / OPENING);
}
static int still(uint64_t now) { return st.on && !st.closing && openness(now) >= 1 && !turning(now); }

static void fill(void) {  /* the list again: what was used since */
    uint32_t c = arks_changes();
    if (c == st.list && book.nspreads) return;
    uint32_t was = book.nspreads ? arkbook_print(&book) : 0;
    arkbook_fill(&book), st.list = c;
    if (arkbook_print(&book) == was) return;
    memset(st.place, 0, sizeof st.place), st.from = st.to = 0;
    for (int i = 0; painter && i < 2 * book.nspreads; i++) want[i] = 1, asked[i]++, uploaded[i] = 0;  /* other Arks than the pages drawn so far */
}

void arkshow_open(void) {
    host_lock(&lock);
    fill();
    if (book.nspreads) {
        st.on = 1, st.closing = st.shut = 0, st.send = 0, st.since = now_ms(), st.from = st.to;
        if (!painter) painter = !host_thread_start(paint, NULL, 1u << 20);
        ask_spread(st.to);
    }
    host_unlock(&lock);
    changed();
}

void arkshow_close(uint32_t send) {
    host_lock(&lock);
    if (st.on && !st.closing) {
        uint64_t now = now_ms();
        float open = openness(now);
        st.from = st.to, st.closing = 1, st.send = send, st.since = now - (uint64_t)((1 - open) * CLOSING);  /* from where it is */
    }
    host_unlock(&lock);
    changed();
}
void arkshow_drop(void) {
    host_lock(&lock);
    st.on = st.closing = st.shut = 0, st.from = st.to;
    host_unlock(&lock);
    changed();
}
int arkshow_on(void) {
    host_lock(&lock);
    int on = st.on;
    host_unlock(&lock);
    return on;
}

int arkshow_tick(uint32_t *send) {
    static int was_still;
    host_lock(&lock);
    uint64_t now = now_ms();
    int done = 0;
    if (st.on) settle(now);
    if (st.on && st.closing && openness(now) <= 0) st.on = st.closing = 0, *send = st.send, done = 1;
    int s = still(now);
    if (s != was_still) was_still = s, changed();
    if (s && arks_changes() != st.list) fill(), ask_spread(st.to);
    host_unlock(&lock);
    return done;
}

int arkshow_hurry(void) {
    host_lock(&lock);
    uint64_t now = now_ms();
    int moving = st.on && (st.closing || openness(now) < 1 || turning(now));
    if (moving) st.since = now - OPENING, st.from = st.to;
    host_unlock(&lock);
    if (moving) changed();
    return moving;
}

static void go(int to) {  /* under lock */
    if (to < 0 || to >= book.nspreads || to == st.to || st.closing) return;
    st.from = st.to, st.to = to, st.turned = now_ms();
    ask_spread(to);
    changed();
}
void arkshow_turn(int by) {
    host_lock(&lock);
    go(st.to + by);
    host_unlock(&lock);
}
void arkshow_tab(int tab) {
    host_lock(&lock);
    for (int i = 0; i < book.nspreads; i++)
        if (book.spread[i].tab == tab) {
            go(i);
            break;
        }
    host_unlock(&lock);
}
static void pick(int place) {  /* under lock */
    if (place < 0 || place >= book.spread[st.to].n || place == st.place[st.to]) return;
    st.place[st.to] = place;
    ask_for(2 * st.to + 1);
    changed();
}
void arkshow_pick(int place) {
    host_lock(&lock);
    pick(place);
    host_unlock(&lock);
}
void arkshow_move(int way) {
    host_lock(&lock);
    int n = book.nspreads ? book.spread[st.to].n : 0, cols = n > 16 ? 5 : 4, at = st.place[st.to];
    if (way == ARKSHOW_LEFT && at % cols == 0) go(st.to - 1);
    else if (way == ARKSHOW_RIGHT && (at % cols == cols - 1 || at == n - 1)) go(st.to + 1);
    else if (way == ARKSHOW_DOWN && at + cols >= n) pick(at / cols < (n - 1) / cols ? n - 1 : at);
    else pick(at + (way == ARKSHOW_LEFT ? -1 : way == ARKSHOW_RIGHT ? 1 : way == ARKSHOW_UP ? -cols : cols));
    host_unlock(&lock);
}

int arkshow_state(ArkshowState *s) {
    host_lock(&lock);
    uint64_t now = now_ms();
    int on = st.on && book.nspreads;
    if (on) {
        *s = (ArkshowState){.spread = book.spread[st.to], .number = st.to, .spreads = book.nspreads, .place = st.place[st.to],
                            .still = still(now), .tabs = !st.closing && openness(now) >= 1};
        s->line = book.entry[s->spread.first + s->place].line;
    }
    host_unlock(&lock);
    return on;
}

int arkshow_tab_picture(const UiCanvas *c, int tab, float x, float y, float size) {
    if (tab < 0 || tab >= TABS) return 0;
    const uint8_t *px = __atomic_load_n(&tab_px[tab].px, __ATOMIC_ACQUIRE);  /* made once, kept */
    if (!px) return 0;
    ui_image(c, px, tab_px[tab].w, tab_px[tab].h, x, y, size, size, 0);
    return 1;
}

/* ---- the present's side */

void arkshow_upload(VkCommandBuffer cmd, uint32_t w, uint32_t h) {
    float s, x, y;
    arkshow_fit((float)w, (float)h, &s, &x, &y);
    if (s > 4) s = 4;
    host_lock(&lock);
    if (fabsf(s - scale) > 0.001f) {  /* another window size: the open pages again */
        scale = s;
        if (st.on && book.nspreads) ask_spread(st.to);
    }
    /* What is seen first goes first; a few a frame, so none waits for the whole book */
    int order[BOOK_TEX], n = 0, first[] = {BOOK_COVER, BOOK_BOARD, BOOK_LINING, BOOK_BLANK, 2 * st.to, 2 * st.to + 1, 2 * st.from, 2 * st.from + 1};
    for (size_t i = 0; i < sizeof first / sizeof *first; i++) order[n++] = first[i];
    for (int i = 0; i < BOOK_TEX && n < BOOK_TEX; i++) {
        int in = 0;
        for (int k = 0; k < n; k++) in |= order[k] == i;
        if (!in) order[n++] = i;
    }
    uint64_t now = now_ms();
    int moving = st.on && !still(now) && openness(now) > 0.02f;
    size_t budget = 6u << 20;  /* bytes a frame: a page, or two small ones, about 2 ms */
    for (int i = 0; i < n && budget; i++) {
        Waiting *p = &waiting[order[i]];
        if (!p->px || (moving && uploaded[order[i]])) continue;  /* a better drawing of a page waits until nothing moves */
        if (!book3d_picture(cmd, order[i], p->px, (uint32_t)p->w, (uint32_t)p->h)) uploaded[order[i]] = 1;
        size_t bytes = (size_t)p->w * (size_t)p->h * 4;
        budget = bytes < budget ? budget - bytes : 0;
        free(p->px), p->px = NULL;
    }
    host_unlock(&lock);
}

void arkshow_draw(VkCommandBuffer cmd, VkFormat format, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    static int frame;
    host_lock(&lock);
    uint64_t now = now_ms();
    /* It starts once what it opens on is there: with the made pages in the first frames, without them in about a third of a second */
    if (st.on && !st.closing && openness(now) < 0.02f && !(uploaded[BOOK_COVER] && uploaded[BOOK_BOARD] && uploaded[BOOK_BLANK] &&
        uploaded[BOOK_LINING] && uploaded[2 * st.to] && uploaded[2 * st.to + 1]))
        st.since = now;
    int on = st.on && book.nspreads;
    BookPose p = {st.from, st.to, (float)(now - st.turned), openness(now), {0}};
    if (on && still(now)) {  /* the ring round the picked Ark */
        int n = book.spread[st.to].n, at = st.place[st.to], cols = n > 16 ? 5 : 4;
        arkbook_place(cols, at, p.ring);
    }
    host_unlock(&lock);
    if (on) book3d_draw(cmd, format, x, y, w, h, &p, frame++);
}
