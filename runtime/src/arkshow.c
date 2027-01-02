/* The Ark Book in the game (arkshow.h). */
#include "arkshow.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_filesystem.h>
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
static Bc7Picture waiting[BOOK_TEX];
static uint8_t want[BOOK_TEX];       /* pages the painter should draw */
static uint32_t asked[BOOK_TEX];     /* goes up with each change, so an outdated drawing isn't shown */
static float scale;                  /* pixels a unit in this window; 0: not known yet, nothing is drawn until then */
static struct { uint8_t *px; int w, h; } tab_px[TABS];
static int painter;                  /* 1: the thread runs */
static int uploaded[BOOK_TEX];       /* pictures the card has */
static int loaded, rest;             /* the made pages were taken; the painter should give back the pictures' files */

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

static const char *made_path(void) {
    const char *path = getenv("YW4_ARK_BOOK");
    return path && *path ? path : "work/arkbook/pages.bin";
}
static int take_made_pages(const ArkBook *b) {
    FILE *f = fopen(made_path(), "rb");
    uint32_t head[5];
    if (!f) return 0;
    int got = 0, half = scale <= 0.92f;  /* a small window: their half size is all it can show, a quarter of the memory */
    if (fread(head, sizeof head, 1, f) == 1 && head[0] == ARKBOOK_MAGIC && head[1] == ARKBOOK_FORMAT && head[4] == arkbook_print(b))
        for (uint32_t i = 0; i < head[2]; i++) {
            uint32_t at[4];
            if (fread(at, sizeof at, 1, f) != 1 || at[0] >= BOOK_TEX || at[1] > 4096 || at[2] > 4096 || !at[3] || at[3] > 5 ||
                !(at[1] >> (at[3] - 1)) || !(at[2] >> (at[3] - 1))) break;
            Bc7Picture p = {.w = at[1], .h = at[2], .levels = at[3]};
            if (half && p.levels > 1) {
                if (fseek(f, (long)bc7_size(p.w, p.h), SEEK_CUR)) break;
                p.w >>= 1, p.h >>= 1, p.levels--;
            }
            size_t n = bc7_picture_size(p.w, p.h, p.levels);
            p.data = malloc(n);
            if (!p.data || fread(p.data, 1, n, f) != n) {
                free(p.data);
                break;
            }
            host_lock(&lock);
            if (waiting[at[0]].data || uploaded[at[0]]) free(p.data);  /* drawn meanwhile, for this window */
            else waiting[at[0]] = p;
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

/* Draws one of the pages asked for; 0: there is none */
static int paint_one(void) {
    static ArkBook b;  /* this thread's copy */
    int n = -1, entry = -1;
    host_lock(&lock);
    for (int i = 0; i < BOOK_TEX && n < 0; i++)
        if (want[i]) n = i;
    if (n < 0) return host_unlock(&lock), 0;
    want[n] = 0, b = book;
    uint32_t ask = asked[n];
    float s = scale;
    if (n < 2 * b.nspreads && n & 1) entry = b.spread[n / 2].first + st.place[n / 2];
    host_unlock(&lock);
    UiCanvas c;
    int cover = n >= BOOK_COVER && n != BOOK_BLANK;
    if (!canvas(&c, cover ? ARKBOOK_COVER_W : ARKBOOK_PAGE_W, cover ? ARKBOOK_COVER_H : ARKBOOK_PAGE_H, s)) return 1;
    if (n == BOOK_COVER) arkbook_draw_cover(&c);
    else if (n == BOOK_LINING) arkbook_draw_lining(&c);
    else if (n == BOOK_BOARD) arkbook_draw_board(&c);
    else if (n == BOOK_BLANK || n & 1) arkbook_draw_right(&c, &b, n == BOOK_BLANK ? -1 : entry);
    else arkbook_draw_left(&c, &b, n / 2, -1);
    Bc7Picture p = bc7_picture(c.px, (uint32_t)c.w, (uint32_t)c.h);
    free(c.px);
    host_lock(&lock);
    if (p.data && (ask == asked[n] || !waiting[n].data)) {
        free(waiting[n].data);
        waiting[n] = p, p.data = NULL;
    }
    host_unlock(&lock);
    free(p.data);
    return 1;
}
static void paint_asked(void) {
    while (paint_one()) {}
}

static void paint(void *arg) {
    (void)arg;
    static ArkBook b;
    int files = 0, make = 0;
    for (;;) {
        host_lock(&lock);
        int any = 0, take, back;
        for (;;) {
            for (int i = 0; i < BOOK_TEX; i++) any |= want[i];
            take = st.on && !loaded, back = rest;
            if (scale > 0 && (any || take || back || make)) break;
            host_cond_wait(&wake, &lock, -1);
        }
        rest = 0;
        if (take) loaded = 1, b = book;
        host_unlock(&lock);
        if (back && !take) {
            arkfiles_done(), ui_rest(), files = make = 0;
            continue;
        }
        if (take) {
            uint64_t t0 = now_ms();
            int made = take_made_pages(&b);
            if (!made) {  /* none, or of other mods: the cover first, then what is open, then all of them into the file */
                host_lock(&lock);
                want[BOOK_COVER] = want[BOOK_LINING] = want[BOOK_BOARD] = want[BOOK_BLANK] = 1;
                host_unlock(&lock);
                make = 1;
            }
            fprintf(stderr, "yw4: ark book: %d made pages in %llu ms\n", made, (unsigned long long)(now_ms() - t0));
        }
        if (!files) {
            uint64_t t0 = now_ms();
            arkfiles_open(), files = 1;
            for (int t = ARKTAB_TRIBE; t < TABS; t++) {  /* once, kept */
                UiCanvas c;
                if (tab_px[t].px || !canvas(&c, TAB_PX, TAB_PX, 1)) continue;
                arkbook_draw_tab(&c, t, 0, 0, TAB_PX);
                tab_px[t].w = c.w, tab_px[t].h = c.h;
                __atomic_store_n(&tab_px[t].px, c.px, __ATOMIC_RELEASE);
            }
            changed();
            fprintf(stderr, "yw4: ark book: the pictures' files in %llu ms\n", (unsigned long long)(now_ms() - t0));
        }
        paint_asked();
        if (make) {
            uint64_t t0 = now_ms();
            make = 0;
            SDL_CreateDirectory("work/arkbook");
            if (!arkbook_save(&b, made_path(), paint_asked))
                fprintf(stderr, "yw4: ark book: the pages made for these mods in %llu ms: %d\n", (unsigned long long)(now_ms() - t0), take_made_pages(&b));
        }
    }
}

static void ask_for(int n) {  /* under lock */
    want[n] = 1, asked[n]++;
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
    for (int i = 0; painter && i < BOOK_TEX; i++) asked[i]++, uploaded[i] = 0, free(waiting[i].data), waiting[i].data = NULL;
    loaded = 0;  /* other Arks than the pages are of */
}

void arkshow_open(void) {
    host_lock(&lock);
    fill();
    if (book.nspreads) {
        st.on = 1, st.closing = st.shut = 0, st.send = 0, st.since = now_ms(), st.from = st.to;
        if (!painter) painter = !host_thread_start(paint, NULL, 1u << 20);
        ask_spread(st.to), rest = 0;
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

static uint64_t last_shown;  /* present thread; 0: nothing to give back */

void arkshow_rest(void) {
    if (!last_shown || now_ms() - last_shown < 20000) return;
    host_lock(&lock);
    if (!st.on) {
        size_t bytes = book3d_release();
        last_shown = 0;
        for (int i = 0; i < BOOK_TEX; i++) want[i] = 0, asked[i]++, uploaded[i] = 0, free(waiting[i].data), waiting[i].data = NULL;
        for (int i = 0; i < ARKBOOK_SPREADS; i++) st.place[i] = i == st.to ? st.place[i] : 0;  /* as the made pages show them */
        loaded = 0, rest = 1;
        host_cond_signal(&wake);
        fprintf(stderr, "yw4: ark book: put away, %.1f MB of pictures\n", (double)bytes / 1e6);
    }
    host_unlock(&lock);
}

void arkshow_upload(VkCommandBuffer cmd, uint32_t w, uint32_t h) {
    last_shown = now_ms();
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
    size_t budget = 3u << 20;  /* bytes a frame: two pages, or eight small ones */
    for (int i = 0; i < n && budget; i++) {
        Bc7Picture *p = &waiting[order[i]];
        if (!p->data || (moving && uploaded[order[i]])) continue;  /* a better drawing of a page waits until nothing moves */
        if (!book3d_picture(cmd, order[i], p)) uploaded[order[i]] = 1;
        size_t bytes = bc7_picture_size(p->w, p->h, p->levels);
        budget = bytes < budget ? budget - bytes : 0;
        free(p->data), p->data = NULL;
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
