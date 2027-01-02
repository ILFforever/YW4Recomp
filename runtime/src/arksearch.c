/* Finding Arks in the Ark Book (arksearch.h). */
#include "arksearch.h"

#include <stdlib.h>
#include <string.h>

int arkfind_empty(const ArkFind *f) {
    return !f->text[strspn(f->text, " ")] && !f->kind && !f->tribe && !f->rank && !f->unused && !f->favs;
}

int arkfind_kind(const ArkEntry *e) {
    const Ark *a = &e->line.ark;
    return a->kind == ARK_ITEMS ? ARKKIND_GENERAL : a->kind == ARK_TRIBE ? ARKKIND_TRIBE : a->rank ? ARKKIND_YOKAI : ARKKIND_SPECIAL;
}

/* As it is compared: small letters without accents (arks_fold), no apostrophes, a space for a hyphen, single spaces */
static void plain(char *out, size_t size, const char *s) {
    char t[256];
    arks_fold(t, sizeof t, s);
    size_t n = 0;
    for (const char *p = t; *p && n + 1 < size; p++) {
        if (*p == '\'') continue;
        if (!strncmp(p, "\xe2\x80\x99", 3)) {  /* the curly one */
            p += 2;
            continue;
        }
        char c = *p == '-' ? ' ' : *p;
        if (c == ' ' && (!n || out[n - 1] == ' ')) continue;
        out[n++] = c;
    }
    out[n] = 0;
}

/* 0: s begins with q, 1: a word in it does, -1: neither. Japanese has no spaces between words: anywhere counts as a word. */
static int begins(const char *s, const char *q, size_t n) {
    if (!strncmp(s, q, n)) return 0;
    for (const char *p = s; (p = strstr(p, q)); p++)
        if (p[-1] == ' ' || (unsigned char)*q >= 0x80) return 1;
    return -1;
}

typedef struct {
    float far;  /* how far from what was typed */
    int at, rank;
    char name[ARK_NAME_MAX];
} Match;
static int by_match(const void *x, const void *y) {
    const Match *a = x, *b = y;
    return a->far != b->far ? (a->far > b->far ? 1 : -1) : a->at - b->at;
}
static int by_name(const void *x, const void *y) {
    const Match *a = x, *b = y;
    int c = strcmp(a->name, b->name);
    return c ? c : by_match(x, y);
}
static int by_rank(const void *x, const void *y) {
    const Match *a = x, *b = y;
    return a->rank != b->rank ? b->rank - a->rank : by_match(x, y);
}

void arkfind_run(const ArkFind *f, const ArkEntry *e, int n, const char *(*label)(const ArkEntry *e), ArkFound *out) {
    memset(out, 0, sizeof *out);
    memset(out->prize, -1, sizeof out->prize);
    if (arkfind_empty(f)) return;
    Match *m = malloc((size_t)(n > 0 ? n : 1) * sizeof *m);
    if (!m) return;
    char q[ARKFIND_TEXT], t[ARK_NAME_MAX];
    plain(q, sizeof q, f->text);
    size_t len = strlen(q);
    while (len && q[len - 1] == ' ') q[--len] = 0;
    int found = 0;
    for (int i = 0; i < n && i < ARKBOOK_ENTRIES; i++) {
        const Ark *a = &e[i].line.ark;
        if ((f->kind && arkfind_kind(&e[i]) != f->kind) || (f->tribe && a->tribe != f->tribe) || (f->rank && a->rank != f->rank) ||
            (f->unused && !e[i].line.left) || (f->favs && !e[i].fav)) continue;
        Match *o = &m[found];
        *o = (Match){.at = i, .rank = a->rank};
        plain(o->name, sizeof o->name, a->name);
        if (len) {
            const char *also = label ? label(&e[i]) : NULL;
            int k = begins(o->name, q, len), l = -1;
            if (also && *also) plain(t, sizeof t, also), l = begins(t, q, len);
            if (k < 0 || (l >= 0 && l < k)) k = l;
            if (k < 0) {
                arks_tribe_name(a->tribe, t);
                char tribe[ARK_TRIBE_MAX];
                plain(tribe, sizeof tribe, t);
                if (a->tribe && !strncmp(tribe, q, len)) k = 2;
            }
            o->far = (float)k;
            for (int p = 0; k < 0 && p < a->nprizes; p++) {  /* the likeliest are first */
                plain(t, sizeof t, a->prize[p].name);
                if (begins(t, q, len) < 0) continue;
                o->far = 4 - a->prize[p].chance, out->prize[i] = (int8_t)p, out->prizes++;
                k = 3;
            }
            if (k < 0) continue;
        }
        found++;
    }
    qsort(m, (size_t)found, sizeof *m, f->by == ARKBY_NAME ? by_name : f->by == ARKBY_RANK ? by_rank : by_match);
    for (int i = 0; i < found; i++) out->at[i] = (uint16_t)m[i].at;
    out->n = found;
    free(m);
}
