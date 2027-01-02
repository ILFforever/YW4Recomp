/* The Ark Book in the game (arkshow.h). */
#include "arkshow.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_timer.h>

#include "arkfavs.h"
#include "arkfiles.h"
#include "book3d.h"
#include "host.h"

enum { OPENING = 2300, CLOSING = 1500, FADING = 200 };  /* ms */

static HostLock lock = HOST_LOCK_INIT;
static HostCond wake = HOST_COND_INIT;
/* under lock */
static struct {
    int on, closing, shut;      /* shut: closed, not told yet */
    uint32_t send;
    uint64_t since;             /* when it began to open or close */
    int fade;                   /* it comes or goes lying open, by fading: for an Ark that is used, and after its prizes */
    int next_at_once, at_once;  /* it opens without the turning (arkshow_at_once): asked for, and waiting for its pages */
    int from, to;               /* turning, if they differ */
    uint64_t turned;
    int place[ARKBOOK_SPREADS]; /* by slot: the picked Ark of each spread, what its right page shows */
    int opened;                 /* it was open before: it opens where it was */
    int before;                 /* the index: the slot it was opened from */
    int kind, a;                /* the index: the chosen spot's */
    int over;                   /* the filter (ARKOPT_) whose tag the mouse is on; -1: none */
    uint32_t list;              /* arks_changes the book was filled at */
} st = {.over = -1};
static ArkBook book;
static uint32_t changes;

/* A page waiting to go to the card */
static Bc7Picture waiting[BOOK_TEX];
static uint8_t want[BOOK_TEX];       /* pages the painter should draw: 2 now, 1 when it has time */
static uint32_t asked[BOOK_TEX];     /* goes up with each change, so an outdated drawing isn't shown */
static float scale;                  /* pixels a unit in this window; 0: not known yet, nothing is drawn until then */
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
    if (fread(head, sizeof head, 1, f) == 1 && head[0] == ARKBOOK_MAGIC && head[1] == ARKBOOK_FORMAT && head[4] == (arkbook_print(b) ^ arkfiles_pictures_print()))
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
    int n = -1, spread = -1, place = 0;
    host_lock(&lock);
    for (int p = 2; p && n < 0; p--)
        for (int i = 0; i < BOOK_TEX && n < 0; i++)
            if (want[i] == p) n = i;
    if (n < 0) return host_unlock(&lock), 0;
    want[n] = 0, b = book;
    uint32_t ask = asked[n];
    float s = scale;
    if (n < BOOK_COVER) spread = arkbook_slot(&b, n / 2), place = st.place[n / 2];
    host_unlock(&lock);
    if (n < BOOK_COVER && spread < 0) return 1;  /* a page of favourites that is gone */
    UiCanvas c;
    int cover = n >= BOOK_COVER && n != BOOK_BLANK;
    if (!(n == BOOK_TABS ? canvas(&c, 2 * BOOK_TAB_W, BOOK_NTABS * BOOK_TAB_H, s)
                         : canvas(&c, cover ? ARKBOOK_COVER_W : ARKBOOK_PAGE_W, cover ? ARKBOOK_COVER_H : ARKBOOK_PAGE_H, s))) return 1;
    if (n == BOOK_COVER) arkbook_draw_cover(&c);
    else if (n == BOOK_LINING) arkbook_draw_lining(&c);
    else if (n == BOOK_BOARD) arkbook_draw_board(&c);
    else if (n == BOOK_TABS) arkbook_draw_tabs(&c);
    else if (n == BOOK_BLANK || n & 1) arkbook_draw_right(&c, &b, spread, place);
    else arkbook_draw_left(&c, &b, spread);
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
                want[BOOK_COVER] = want[BOOK_LINING] = want[BOOK_BOARD] = want[BOOK_BLANK] = want[BOOK_TABS] = 2;
                host_unlock(&lock);
                make = 1;
            }
            fprintf(stderr, "yw4: ark book: %d made pages in %llu ms\n", made, (unsigned long long)(now_ms() - t0));
        }
        if (!files) {
            uint64_t t0 = now_ms();
            arkfiles_open(), files = 1;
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

static void ask(int n, int how) {  /* under lock */
    if (want[n] < how) want[n] = (uint8_t)how;
    asked[n]++;
    host_cond_signal(&wake);
}
static int left_of(int spread) { return 2 * book.spread[spread].slot; }
static int right_of(int spread) { return 2 * book.spread[spread].slot + 1; }
static void ask_spread(int i) { ask(right_of(i), 2), ask(left_of(i), 2); }
/* The pages the build didn't make, for when they turn past: the favourites and the index */
static void ask_ours(int again) {  /* again: also those there are, what is on them changed */
    for (int i = 0; i < 2 * book.nspreads; i++) {
        int n = 2 * book.spread[i / 2].slot + (i & 1);
        if (n >= 2 * book.nown && (again || (!uploaded[n] && !waiting[n].data))) ask(n, 1);
    }
}

/* ---- where things are. Under lock. */

static int turning(uint64_t now) { return st.from != st.to && (float)(now - st.turned) < book3d_turn_ms(st.from, st.to); }
static void settle(uint64_t now) {
    if (st.from != st.to && !turning(now)) st.from = st.to, changed();
}
static float openness(uint64_t now) {
    if (st.fade) return 1;
    float t = (float)(now - st.since);
    return st.closing ? fmaxf(0, 1 - t / CLOSING) : fminf(1, t / OPENING);
}
static float gone(uint64_t now) {  /* faded away: 0 not at all .. 1 */
    float t = (float)(now - st.since) / FADING;
    return !st.fade ? 0 : fmaxf(0, fminf(1, st.closing ? t : 1 - t));
}
static int still(uint64_t now) { return st.on && !st.closing && openness(now) >= 1 && !turning(now); }

static void fill(void) {  /* the list again: what was used since */
    uint32_t c = arks_changes();
    if (c == st.list && book.nspreads) return;
    uint32_t was = book.nspreads ? arkbook_print(&book) : 0;
    int row = book.index.row;
    arkbook_fill(&book), st.list = c;
    if (arkbook_print(&book) == was) {  /* browsing goes on where it was: the results' row too, and with the used ones hidden the next Ark */
        int n = book.index.found.n, rows = (n + 3) / 4, last = rows > ARKBOOK_ROWS ? rows - ARKBOOK_ROWS : 0, *at = &st.place[ARKBOOK_SEARCH_SLOT];
        book.index.row = row < last ? row : last;
        if (*at >= n) *at = n ? n - 1 : 0;
        if (st.kind == ARKSPOT_PLACE) st.a = *at;
        ask_ours(1);
        return;
    }
    memset(st.place, 0, sizeof st.place), st.opened = 0;
    for (int i = 0; painter && i < BOOK_TEX; i++) asked[i]++, uploaded[i] = 0, free(waiting[i].data), waiting[i].data = NULL;
    loaded = 0;  /* other Arks than the pages are of */
}

void arkshow_at_once(void) {
    host_lock(&lock);
    st.next_at_once = 1;
    host_unlock(&lock);
}
void arkshow_open(void) {
    host_lock(&lock);
    fill();
    if (book.nspreads) {
        if (!st.opened) st.opened = 1, st.to = book.nfav ? 0 : arkbook_slot(&book, 0);  /* the favourites, if there are any */
        st.at_once = st.next_at_once, st.next_at_once = 0;
        st.on = 1, st.closing = st.shut = st.fade = 0, st.send = 0, st.since = now_ms(), st.from = st.to;
        if (!painter) painter = !host_thread_start(paint, NULL, 1u << 20);
        ask_spread(st.to), ask_ours(0), ask(BOOK_TABS, 1), rest = 0;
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
        st.fade = send && open >= 1;
        if (st.fade) st.since = now;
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
    if (st.on && st.closing && (st.fade ? gone(now) >= 1 : openness(now) <= 0)) st.on = st.closing = 0, *send = st.send, done = 1;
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

static int searching(void) { return st.on && book.nspreads && book.spread[st.to].tab == ARKTAB_SEARCH; }
static int slot_now(void) { return book.spread[st.to].slot; }

static void go(int to) {  /* under lock */
    if (to < 0 || to >= book.nspreads || to == st.to || st.closing) return;
    if (book.spread[to].tab == ARKTAB_SEARCH && !searching()) st.before = slot_now();
    st.from = st.to, st.to = to, st.turned = now_ms();
    book.index.note = 0;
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
void arkshow_next_tab(int by) {
    host_lock(&lock);
    int tab = st.on && book.nspreads ? book.spread[st.to].tab + by : -1;
    host_unlock(&lock);
    if (tab >= ARKTAB_FAVOURITES && tab <= ARKTAB_GENERAL) arkshow_tab(tab);
}
static void pick(int place) {  /* under lock */
    if (place < 0 || place >= book.spread[st.to].n || place == st.place[slot_now()]) return;
    st.place[slot_now()] = place;
    ask(right_of(st.to), 2);
    changed();
}
void arkshow_pick(int place) {
    host_lock(&lock);
    pick(place);
    host_unlock(&lock);
}

/* ---- the index */
static void index_again(void) { ask(left_of(st.to), 2), changed(); }  /* under lock */

static void find_again(void) {  /* under lock: what is looked for was changed */
    int i = arkbook_slot(&book, ARKBOOK_SEARCH_SLOT);
    arkbook_find(&book);
    st.place[ARKBOOK_SEARCH_SLOT] = 0;
    if (i >= 0) ask(left_of(i), 2), ask(right_of(i), 2);
    changed();
}

void arkshow_search(int on) {
    host_lock(&lock);
    if (on && !searching()) {
        st.kind = arkfind_empty(&book.index.find) ? ARKSPOT_FIELD : ARKSPOT_PLACE, st.a = 0;
        go(arkbook_slot(&book, ARKBOOK_SEARCH_SLOT));
    } else if (!on && searching()) {
        int i = arkbook_slot(&book, st.before);
        go(i < 0 ? 0 : i);
    }
    host_unlock(&lock);
}

void arkshow_text(const char *text, int cursor, int typing) {
    host_lock(&lock);
    ArkIndex *x = &book.index;
    int other = strncmp(x->find.text, text, sizeof x->find.text - 1) != 0;
    if (typing && !x->typing) st.kind = ARKSPOT_FIELD;
    if (other || x->cursor != cursor || x->typing != typing) {
        x->cursor = cursor, x->typing = typing;
        x->back = 0, st.over = -1;  /* typing goes on: a mouse only left lying on a tag doesn't mean it */
        if (other) snprintf(x->find.text, sizeof x->find.text, "%s", text), find_again();
        else if (book.nspreads) ask(2 * ARKBOOK_SEARCH_SLOT, searching() ? 2 : 1), changed();
    }
    host_unlock(&lock);
}

/* under lock: the chosen spot's number in s, the first one's when it is gone */
static int chosen(const ArkSpot *s, int n) {
    for (int i = 0; i < n; i++)
        if (s[i].kind == st.kind && s[i].a == st.a) return i;
    for (int i = 0; i < n; i++)
        if (s[i].kind == (book.index.note ? ARKSPOT_OPTION : ARKSPOT_FIELD)) return i;
    return 0;
}
static void choose(const ArkSpot *s) {  /* under lock */
    st.kind = s->kind, st.a = s->a;
    if (s->kind == ARKSPOT_PLACE) pick(s->a);
    changed();
}
static void row_to(int row) {  /* under lock: the results from this row on */
    int rows = (book.index.found.n + 3) / 4, last = rows > ARKBOOK_ROWS ? rows - ARKBOOK_ROWS : 0;
    row = row < 0 ? 0 : row > last ? last : row;
    if (row != book.index.row) book.index.row = row, index_again();
}

/* The next spot that way: the nearest, sideways counting double */
static void index_move(int way) {  /* under lock */
    st.over = -1;
    ArkSpot s[ARKBOOK_SPOTS];
    int n = arkbook_spots(&book, s), at = chosen(s, n), to = -1;
    if (!n) return;
    if (s[at].kind == ARKSPOT_PLACE) {  /* among the results: by their order, the page following */
        int p = s[at].a, all = book.index.found.n;
        if (way == ARKSHOW_LEFT || way == ARKSHOW_RIGHT) p += way == ARKSHOW_LEFT ? (p % 4 ? -1 : 0) : p % 4 < 3 && p + 1 < all ? 1 : 0;
        else if (way == ARKSHOW_DOWN) p = p + 4 < all ? p + 4 : p / 4 < (all - 1) / 4 ? all - 1 : p;
        else p -= 4;
        if (p >= 0) {
            st.kind = ARKSPOT_PLACE, st.a = p;
            if (p / 4 < book.index.row) row_to(p / 4);
            if (p / 4 >= book.index.row + ARKBOOK_ROWS) row_to(p / 4 - ARKBOOK_ROWS + 1);
            pick(p), changed();
            return;
        }
    }
    float best = 1e9f, x = s[at].x + s[at].w / 2, y = s[at].y + s[at].h / 2;
    for (int i = 0; i < n; i++) {
        float ix = s[i].x + s[i].w / 2, iy = s[i].y + s[i].h / 2, on, side;
        if (way == ARKSHOW_LEFT || way == ARKSHOW_RIGHT) {
            on = way == ARKSHOW_LEFT ? x - ix : ix - x;
            side = fabsf(iy - y);
            if (side > (s[i].h + s[at].h) / 2) continue;  /* not in this line */
        } else {
            on = way == ARKSHOW_UP ? s[at].y - (s[i].y + s[i].h) + 1 : s[i].y - (s[at].y + s[at].h) + 1;
            side = fmaxf(0, fmaxf(s[i].x - x, x - (s[i].x + s[i].w)));
        }
        if (i == at || on <= 0 || on + 2 * side >= best) continue;
        best = on + 2 * side, to = i;
    }
    if (to >= 0) choose(&s[to]);
}

void arkshow_hover(int spot) {
    host_lock(&lock);
    ArkSpot s[ARKBOOK_SPOTS];
    int n = searching() && !book.index.note ? arkbook_spots(&book, s) : 0;
    st.over = spot >= 0 && spot < n && s[spot].kind == ARKSPOT_TAG ? s[spot].a : -1;
    host_unlock(&lock);
}

static int tags(int what[ARKOPT_FAVS + 1]) {  /* under lock: the filters that have a tag, from the left */
    ArkSpot s[ARKBOOK_SPOTS];
    int n = searching() && !book.index.note ? arkbook_spots(&book, s) : 0, k = 0;
    for (int i = 0; i < n; i++)
        if (s[i].kind == ARKSPOT_TAG) what[k++] = s[i].a;
    return k;
}
void arkshow_back(int back) {
    host_lock(&lock);
    int what[ARKOPT_FAVS + 1], n = tags(what);
    st.over = -1;
    back = back < 0 ? 0 : back > n ? n : back;
    if (back != book.index.back) book.index.back = back, index_again();
    host_unlock(&lock);
}
void arkshow_untag(int i) {
    host_lock(&lock);
    ArkFind *f = &book.index.find;
    int *o[] = {[ARKOPT_KIND] = &f->kind, [ARKOPT_TRIBE] = &f->tribe, [ARKOPT_RANK] = &f->rank, [ARKOPT_BY] = &f->by,
                [ARKOPT_UNUSED] = &f->unused, [ARKOPT_FAVS] = &f->favs};
    int what[ARKOPT_FAVS + 1], n = tags(what), want = st.over >= 0 ? st.over : st.kind == ARKSPOT_TAG ? st.a : -1;
    for (int k = 0; i < 0 && k < n; k++)
        if (what[k] == want) i = k;
    if (i < 0) i = n - 1;
    if (i >= 0 && i < n) {
        if (i >= n - book.index.back) book.index.back--;
        *o[what[i]] = 0, st.kind = ARKSPOT_FIELD, st.a = 0, st.over = -1;
        find_again();
    }
    host_unlock(&lock);
}

int arkshow_caret(float x) {
    host_lock(&lock);
    int at = arkbook_caret(&book, x);
    host_unlock(&lock);
    return at;
}

int arkshow_point(int spot) {
    host_lock(&lock);
    ArkSpot s[ARKBOOK_SPOTS];
    int ok = searching() && spot >= 0 && spot < arkbook_spots(&book, s);
    if (ok) choose(&s[spot]);
    host_unlock(&lock);
    return ok;
}

int arkshow_press(char text[ARKFIND_TEXT]) {
    int left = ARKPRESS_DONE;
    host_lock(&lock);
    ArkFind *f = &book.index.find;
    ArkSpot s[ARKBOOK_SPOTS];
    int n = searching() ? arkbook_spots(&book, s) : 0;
    if (n) {
        const ArkSpot *p = &s[chosen(s, n)];
        int place = 0;  /* 1: on to what was found */
        if (p->kind == ARKSPOT_FIELD) left = ARKPRESS_TYPE;
        else if (p->kind == ARKSPOT_PLACE) left = ARKPRESS_USE;
        else if (p->kind == ARKSPOT_FILTER) book.index.note = 1, st.kind = ARKSPOT_OPTION, st.a = ARKOPT_KIND * 16 + f->kind, index_again();
        else if (p->kind == ARKSPOT_CLEAR) {
            int by = f->by;
            *f = (ArkFind){.by = by}, text[0] = 0, left = ARKPRESS_TEXT, st.kind = ARKSPOT_FIELD, st.a = 0;
            find_again();
        } else if (p->kind == ARKSPOT_PRIZE) {
            left = ARKPRESS_TEXT, place = 1;
            snprintf(text, ARKFIND_TEXT, "%s", arkbook_item(&book, (uint32_t)p->a));
        } else if (p->kind == ARKSPOT_TRIBE) f->tribe = p->a, place = 1, find_again();
        else if (p->kind == ARKSPOT_KIND) f->kind = p->a, place = 1, find_again();
        else {
            int what = p->kind == ARKSPOT_TAG ? p->a : p->a >> 4, v = p->kind == ARKSPOT_TAG ? 0 : p->a & 15;
            int *o = what == ARKOPT_KIND ? &f->kind : what == ARKOPT_TRIBE ? &f->tribe : what == ARKOPT_RANK ? &f->rank : what == ARKOPT_BY ? &f->by
                   : what == ARKOPT_UNUSED ? &f->unused : &f->favs;
            *o = (what == ARKOPT_UNUSED || what == ARKOPT_FAVS) && *o ? 0 : v;
            if (p->kind == ARKSPOT_TAG) st.kind = ARKSPOT_FIELD, st.a = 0, st.over = -1;
            find_again();
        }
        if (place) st.kind = ARKSPOT_PLACE, st.a = 0;
    }
    host_unlock(&lock);
    return left;
}

void arkshow_pad(int pad) {
    host_lock(&lock);
    if (book.pad != pad) {
        book.pad = pad;
        if (st.on && book.nspreads) ask(right_of(st.to), 2), ask_ours(1);
    }
    host_unlock(&lock);
}

void arkshow_note(int on) {
    host_lock(&lock);
    ArkIndex *x = &book.index;
    if (on < 0) on = !x->note;
    if (searching() && on != x->note && (!on || !arkfind_empty(&x->find))) {
        x->note = on;
        st.kind = on ? ARKSPOT_OPTION : x->found.n ? ARKSPOT_PLACE : ARKSPOT_FIELD, st.a = on ? ARKOPT_KIND * 16 + x->find.kind : st.place[ARKBOOK_SEARCH_SLOT];
        if (!on && st.kind == ARKSPOT_FIELD) st.a = 0;
        index_again();
    }
    host_unlock(&lock);
}

void arkshow_scroll(int rows) {
    host_lock(&lock);
    if (searching() && !book.index.note) row_to(book.index.row + rows);
    host_unlock(&lock);
}

int arkshow_favourite(void) {
    int on = -1;
    host_lock(&lock);
    int slot = st.on && book.nspreads ? slot_now() : 0, e = st.on ? arkbook_at(&book, st.to, st.place[slot]) : -1;
    if (e >= 0) {
        ArkEntry *x = &book.entry[e];
        on = arkfavs_toggle(x->line.first, x->line.ark.kind == ARK_ITEMS ? "General Ark" : x->line.ark.name);
        x->fav = (uint8_t)on;
        int in_favs = book.spread[st.to].tab == ARKTAB_FAVOURITES, at = st.to;
        arkbook_arrange(&book);
        if (!in_favs) st.to = arkbook_slot(&book, slot);  /* where it was, however many pages come before it now */
        else if (book.spread[at].tab != ARKTAB_FAVOURITES) st.to = at - 1;
        for (int i = 0; i < book.nspreads; i++) {  /* a page may have fewer places now */
            int *p = &st.place[book.spread[i].slot], n = book.spread[i].n;
            if (*p >= n) *p = n ? n - 1 : 0;
        }
        st.from = st.to;
        if (book.index.find.favs) {
            int row = book.index.row, place = st.place[ARKBOOK_SEARCH_SLOT];
            arkbook_find(&book);
            st.place[ARKBOOK_SEARCH_SLOT] = place < book.index.found.n ? place : book.index.found.n ? book.index.found.n - 1 : 0;
            if (st.kind == ARKSPOT_PLACE) st.a = st.place[ARKBOOK_SEARCH_SLOT];
            row_to(row);
        }
        ask_ours(1), ask_spread(st.to);
        for (int i = 0; i < book.nspreads; i++)  /* where the Ark has its own place */
            if (i != st.to && book.spread[i].slot < book.nown && e >= book.spread[i].first && e < book.spread[i].first + book.spread[i].n)
                ask(left_of(i), 1), ask(right_of(i), 1);
    }
    host_unlock(&lock);
    changed();
    return on;
}

void arkshow_move(int way) {
    host_lock(&lock);
    if (searching()) index_move(way);
    else if (st.on && book.nspreads) {
        int n = book.spread[st.to].n, cols = n > 16 ? 5 : 4, at = st.place[slot_now()];
        if (way == ARKSHOW_LEFT && at % cols == 0) go(st.to - 1);
        else if (way == ARKSHOW_RIGHT && (at % cols == cols - 1 || at >= n - 1)) go(st.to + 1);
        else if (way == ARKSHOW_DOWN && at + cols >= n) pick(at / cols < (n - 1) / cols ? n - 1 : at);
        else pick(at + (way == ARKSHOW_LEFT ? -1 : way == ARKSHOW_RIGHT ? 1 : way == ARKSHOW_UP ? -cols : cols));
    }
    host_unlock(&lock);
}

int arkshow_state(ArkshowState *s) {
    host_lock(&lock);
    uint64_t now = now_ms();
    int on = st.on && book.nspreads;
    if (on) {
        const ArkIndex *x = &book.index;
        int place = st.place[slot_now()], e = arkbook_at(&book, st.to, place);
        *s = (ArkshowState){.spread = book.spread[st.to], .number = st.to, .spreads = book.nspreads, .place = place,
                            .still = still(now), .tabs = !st.closing && openness(now) >= 1, .any = e >= 0, .search = searching(),
                            .empty = arkfind_empty(&x->find), .note = x->note, .typing = x->typing, .on_place = st.kind == ARKSPOT_PLACE,
                            .on_field = !x->note && st.kind == ARKSPOT_FIELD, .on_tag = !x->note && st.kind == ARKSPOT_TAG, .over_tag = !x->note && st.over >= 0, .back = x->back};
        int what[ARKOPT_FAVS + 1];
        s->ntags = tags(what);
        if (e >= 0) s->line = book.entry[e].line, s->fav = book.entry[e].fav, arkbook_heart(&book.entry[e], s->heart);
        arkbook_button(&book, s->search, s->button);
        if (s->search) s->nspots = arkbook_spots(&book, s->spot);
    }
    host_unlock(&lock);
    return on;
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
        for (int i = 0; i < ARKBOOK_SPREADS; i++) st.place[i] = book.nspreads && i == slot_now() ? st.place[i] : 0;  /* as the made pages show them */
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
        if (st.on && book.nspreads) ask_spread(st.to), ask(BOOK_TABS, 1);
    }
    /* What is seen first goes first; a few a frame, so none waits for the whole book */
    int order[BOOK_TEX], n = 0, first[] = {BOOK_COVER, BOOK_BOARD, BOOK_LINING, BOOK_BLANK, book.nspreads ? left_of(st.to) : 0,
                                     book.nspreads ? right_of(st.to) : 1, book.nspreads ? left_of(st.from) : 0, book.nspreads ? right_of(st.from) : 1, BOOK_TABS};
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
    int there = book.nspreads && uploaded[BOOK_BOARD] && uploaded[BOOK_BLANK] && uploaded[BOOK_TABS] && uploaded[left_of(st.to)] && uploaded[right_of(st.to)];
    if (st.on && !st.closing && st.at_once) st.since = now, st.at_once = !there, st.fade = there;
    else if (st.on && !st.closing && openness(now) < 0.02f && !(uploaded[BOOK_COVER] && uploaded[BOOK_BOARD] && uploaded[BOOK_BLANK] &&
        uploaded[BOOK_LINING] && uploaded[left_of(st.to)] && uploaded[right_of(st.to)]))
        st.since = now;
    int on = st.on && book.nspreads;
    BookPose p = {.from = st.from, .to = st.to, .turn = (float)(now - st.turned), .open = openness(now), .gone = gone(now),
                  .tab = on ? book.spread[st.to].tab : -1, .tab_was = on ? book.spread[st.from].tab : -1};
    for (int i = 0; i < book.nspreads; i++) p.slot[i] = (uint8_t)book.spread[i].slot;
    if (on && (still(now) || (st.closing && st.fade))) {  /* the ring round the picked Ark */
        int n = book.spread[st.to].n, at = st.place[slot_now()];
        if (searching()) {
            ArkSpot s[ARKBOOK_SPOTS];
            int ns = arkbook_spots(&book, s), i = chosen(s, ns);
            if (book.index.typing)  /* the field says so itself: what Use would take */
                for (i = 0; i < ns && !(s[i].kind == ARKSPOT_PLACE && s[i].a == at); i++) {}
            if (i < ns) p.ring[0] = s[i].x, p.ring[1] = s[i].y, p.ring[2] = s[i].w, p.ring[3] = s[i].h;
        } else if (n) arkbook_place(n > 16 ? 5 : 4, at, p.ring);
    }
    host_unlock(&lock);
    if (on) book3d_draw(cmd, format, x, y, w, h, &p, frame++);
}
