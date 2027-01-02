"""runtime/src/arks.c: the Virtual Ark page's list. The tables, names and numbers are all made up here: a small fake of
the game's objects, with only the fields arks.c reads."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "arks.h"
#include "host.h"

static int bad;
#define CHECK(c) check(__LINE__, c, #c)
static void check(int line, int good, const char *what) {
    if (!good) printf("line %d: %s\n", line, what), bad++;
}
#define SAME(got, want) same(__LINE__, got, want)
static void same(int line, const char *got, const char *want) {
    if (strcmp(got, want)) printf("line %d: got [%s], want [%s]\n", line, got, want), bad++;
}
static void put16(uint8_t *p, int v) { uint16_t u = (uint16_t)v; memcpy(p, &u, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put_list(uint8_t *p, const void *list, int n) {
    uint64_t at = (uint64_t)(uintptr_t)list;
    memcpy(p, &at, 8), put32(p + 8, (uint32_t)n);
}

/* ---- The fake objects */
enum { NROWS = 200, NITEMS = 2000, NNAMES = 1000 };
enum { MAY = 1, TRIBE = 2, COIN = 3, SOUL = 4, SPECIAL = 5, FOOD = 7, KINDS = 8 };
static uint8_t config[0xb0], yokai[0x70], used[0x1f48 + 300 * 8];
static uint8_t rows[NROWS][0x48], infos[KINDS][0x18], tables[KINDS][64][0x18], items[NITEMS][8];
static uint8_t groups[8][0x18], group_kinds[8][KINDS][0x18];
static int ngroups, ngroup_kinds[8];
static uint8_t records[50][0x38], battles[50][0x14];
static int nrows, ntables[KINDS], nitems, nrecords;
static const uint32_t tribe_id[7] = {0, TRIBE_IDS};
static const char *yokai_names[50], *item_names[NNAMES];

static const char *yokai_name(void *ctx, uint32_t id) { return ctx == config && id < 50 ? yokai_names[id] : NULL; }
static const char *item_name(void *ctx, uint32_t id) { return ctx == config && id < NNAMES ? item_names[id] : NULL; }
static const ArkNames names = {config, yokai_name, item_name};

static uint8_t *row(uint32_t number, uint32_t group, uint32_t yokai_id) {
    uint8_t *r = rows[nrows++];
    put32(r, number), put32(r + 4, number), put32(r + 8, group), put32(r + 0xc, yokai_id);
    return r;
}
/* each item: its ID, its weight and, for FOOD, who likes it */
static void table(int kind, uint32_t id, const uint32_t (*of)[3], int n) {
    uint8_t *t = tables[kind][ntables[kind]++];
    put32(t, id), put_list(t + 8, items[nitems], n);
    for (int i = 0; i < n; i++, nitems++)
        put32(items[nitems], of[i][0]), put16(items[nitems] + 4, (int)of[i][2]), put16(items[nitems] + 6, (int)of[i][1]);
}
/* the Arks of a group draw `min` to `max` prizes of a kind; without this, one */
static void draw(uint32_t group, int kind, uint32_t min, uint32_t max) {
    int g = 0;
    while (g < ngroups && memcmp(groups[g], &group, 4)) g++;
    if (g == ngroups) put32(groups[ngroups++], group);
    uint8_t *k = group_kinds[g][ngroup_kinds[g]++];
    put_list(groups[g] + 8, group_kinds[g], ngroup_kinds[g]);
    put32(k, (uint32_t)kind), put_list(k + 8, items[nitems], 3);
    put32(items[nitems], max), put32(items[nitems++] + 4, 10), put32(items[nitems], min), put32(items[nitems++] + 4, 90);
    put32(items[nitems], 9), put32(items[nitems++] + 4, 0);  /* never */
}
#define TABLE(kind, id, ...) \
    table(kind, id, (const uint32_t[][3]){__VA_ARGS__}, sizeof((const uint32_t[][3]){__VA_ARGS__}) / 12)
static uint32_t new_yokai(const char *name, int tribe, int rank) {
    uint8_t *r = records[nrecords], *b = battles[49 - nrecords];  /* the two lists are not in the same order */
    put32(r, (uint32_t)nrecords + 1), put16(r + 0x2e, 49 - nrecords);
    b[4] = (uint8_t)tribe, b[5] = (uint8_t)rank;
    yokai_names[++nrecords] = name;
    return (uint32_t)nrecords;
}
static int read_all(void) {
    for (int k = 0; k < KINDS; k++) put32(infos[k], (uint32_t)k), put_list(infos[k] + 8, tables[k], ntables[k]);
    put_list(config + 0x40, rows, nrows), put_list(config + 0x60, infos, KINDS), put_list(config + 0xa0, groups, ngroups);
    put_list(yokai + 0x40, records, nrecords), put_list(yokai + 0x60, battles, 50);
    return arks_read(config, yokai, used, &names);
}
static void use(uint32_t number, int daily, int at) { ark_uid(number, used + (daily ? 0x1f48 : 8) + at * 8); }

static ArkLine got[ARKS_MAX];
static int ask(ArkQuery q) {
    memset(got, 0, sizeof got);
    return arks_lines(&q, 0, got, ARKS_MAX);
}
/* The names of the lines that match, in order */
static const char *list(ArkQuery q) {
    static char s[4096];
    int n = ask(q);
    *s = 0;
    for (int i = 0; i < n; i++) strcat(strcat(s, i ? "|" : ""), *got[i].ark.name ? got[i].ark.name : "-");
    return s;
}
#define LIST(...) list((ArkQuery){__VA_ARGS__})
static const ArkLine *line(uint32_t number) {  /* the line that sends this Ark */
    static const ArkLine none;
    int n = ask((ArkQuery){0});
    for (int i = 0; i < n; i++)
        if (got[i].ark.number == number) return &got[i];
    printf("no line sends %u\n", (unsigned)number), bad++;
    return &none;
}
static const Ark *ark(uint32_t number) { return &line(number)->ark; }
static void is(uint32_t number, int kind, const char *name, const char *always, const char *gives) {
    const Ark *a = ark(number);
    CHECK(a->kind == kind), SAME(a->name, name), SAME(a->always, always), SAME(a->gives, gives);
}

/* ---- The tests */
static void test_names(void) {
    item_names[1] = "Medal", item_names[2] = "Crown", item_names[3] = "Bread", item_names[4] = "Candle";
    item_names[5] = "Gamma Crest", item_names[6] = "Delta";
    TABLE(MAY, 50, {3, 10}, {4, 30}, {6, 5});
    TABLE(SPECIAL, 60, {2, 1}, {1, 1});
    TABLE(SPECIAL, 61, {99, 1}, {2, 1});
    TABLE(TRIBE, tribe_id[3], {5, 1}, {6, 1});
    uint32_t alpha = new_yokai("Alpha", 2, 4), nameless = new_yokai(NULL, 2, 4);
    uint8_t *r = row(100, 50, alpha);
    put32(r + 0x28, 1), put32(r + 0x40, 3);
    put32(row(101, 50, nameless) + 0x28, 1);
    put32(row(102, 50, 0) + 0x14, 60);
    put32(row(103, 50, 0) + 0x40, 3);
    row(104, 50, 0);
    row(105, 0, 0);
    r = row(106, 0, 0);
    put32(r + 0x28, 99), put32(r + 0x14, 61);
    r = row(107, 50, 0);
    put32(r + 0x28, 1), put32(r + 0x14, 60);
    r = row(108, 0, 0);
    put32(r + 0x40, 4);  /* a tribe without a name */
    CHECK(read_all() == 9 && arks_count() == 9);
    is(100, ARK_YOKAI, "Alpha", "", "Gamma Crest, Delta, Candle, Bread");
    is(101, ARK_PRIZE, "Medal", "", "Candle, Bread, Delta");  /* a gift of the first time isn't one of these */
    is(102, ARK_PRIZE, "Crown", "", "Crown, Medal, Candle, Bread, Delta");
    is(103, ARK_TRIBE, "Gamma Crest", "", "Gamma Crest, Delta, Candle, Bread");
    is(104, ARK_ITEMS, "Candle, Bread", "", "Candle, Bread, Delta");
    is(105, ARK_ITEMS, "", "", "");
    is(106, ARK_PRIZE, "Crown", "", "Crown");  /* or an item without a name */
    is(107, ARK_PRIZE, "Medal", "", "Crown, Medal, Candle, Bread, Delta");
    SAME(ark(101)->first_time, "Medal"), SAME(ark(102)->first_time, ""), SAME(ark(106)->first_time, "");
    SAME(LIST(.search = "medal bread"), "Alpha|Crown|Medal|Medal");
    CHECK(ark(108)->kind == ARK_ITEMS && ark(108)->tribe == 4);
    char t[ARK_TRIBE_MAX];
    arks_tribe_name(3, t), SAME(t, "Gamma Crest");
    arks_tribe_name(4, t), SAME(t, "");
    arks_tribe_name(0, t), SAME(t, "");
    arks_tribe_name(7, t), SAME(t, "");
    arks_tribe_name(-1, t), SAME(t, "");
}

/* The end all six tribes' Arks share goes, whole characters only: here the last byte alike is inside one */
static void tribes_named(const char *const of[6], const char *first, const char *last) {
    char t[ARK_TRIBE_MAX];
    for (int i = 0; i < 6; i++) item_names[10 + i] = of[i];
    read_all();
    arks_tribe_name(1, t), SAME(t, first);
    arks_tribe_name(6, t), SAME(t, last);
}
static void test_tribe_names(void) {
    for (uint32_t i = 0; i < 6; i++) table(TRIBE, tribe_id[i + 1], (const uint32_t[][3]){{10 + i, 1}}, 1);
    put32(row(100, 50, 0) + 0x40, 1);
    tribes_named((const char *const[]){"Red Crest", "Blue Crest", "Green Crest", "Pink Crest", "Grey Crest", "Gold Crest"},
                 "Red", "Gold");
    is(100, ARK_TRIBE, "Red Crest", "Red Crest", "");
    SAME(LIST(.search = "red crest"), "Red Crest");
    tribes_named((const char *const[]){"\xE8\xB5\xA4\xE5\x8D\xB0", "\xE9\x9D\x92\xE5\x8D\xB0", "\xE7\xB7\x91\xE5\x8D\xB0",
                                       "\xE9\xBB\x84\xE5\x8D\xB0", "\xE9\xBB\x92\xE5\x8D\xB0", "\xE7\x99\xBD\xE5\x8D\xB0"},
                 "\xE8\xB5\xA4", "\xE7\x99\xBD");
    tribes_named((const char *const[]){"\xC3\xA1", "\xC2\xA1", "\xC4\xA1", "\xC5\xA1", "\xC6\xA1", "\xC7\xA1"}, "\xC3\xA1", "\xC7\xA1");
    tribes_named((const char *const[]){"Crest", "Blue Crest", "Green Crest", "Pink Crest", "Grey Crest", "Gold Crest"},
                 "Crest", "Gold Crest");  /* one would be empty: all whole */
    tribes_named((const char *const[]){"Red", "Blue", "Green", "Pink", "Grey", "Gold"}, "Red", "Gold");
}

static void test_tribe_rank_daily(void) {
    uint32_t a = new_yokai("Alpha", 2, 4), b = new_yokai("Beta", 7, 7), c = new_yokai("Gamma", 1, 1),
             d = new_yokai("Delta", 1, 1), e = new_yokai("Epsilon", 6, 6);
    put16(records[2] + 0x2e, -1), put16(records[3] + 0x2e, 50);  /* Gamma, Delta: no battle row */
    row(100, 0, a);
    put32(row(101, 0, a) + 0x40, 5);
    put32(row(102, 0, a) + 0x40, 9);
    row(103, 0, b), row(104, 0, c), row(105, 0, d);
    row(106, 0, e)[0x44] = 1;
    row(107, 0, 49);  /* not in the table */
    put32(row(108, 0, 0) + 0x40, 6);
    put32(row(109, 1, a) + 0x40, 0x102);  /* cut to a byte it would be 2 */
    read_all();
    CHECK(ark(100)->tribe == 2 && ark(100)->rank == 4 && !ark(100)->daily);
    CHECK(ark(101)->tribe == 5 && ark(101)->rank == 4);
    CHECK(ark(102)->tribe == 0 && ark(102)->rank == 4);
    CHECK(ark(103)->tribe == 0 && ark(103)->rank == 0);
    CHECK(ark(104)->tribe == 0 && ark(104)->rank == 0);
    CHECK(ark(105)->tribe == 0 && ark(105)->rank == 0);
    CHECK(ark(106)->tribe == 6 && ark(106)->rank == 6 && ark(106)->daily == 1);
    CHECK(ark(107)->tribe == 0 && ark(107)->rank == 0);
    CHECK(ark(108)->tribe == 6 && ark(108)->rank == 0);
    CHECK(ark(109)->tribe == 0);
}

static void test_gives(void) {
    static char made[40][32], wide[40][32], long_name[100];
    item_names[1] = "Medal", item_names[2] = "Bread", item_names[3] = "Candle", item_names[4] = "Bread";
    item_names[5] = "", item_names[6] = "Read", item_names[7] = "Can";
    TABLE(MAY, 50, {1, 5}, {2, 20}, {0, 90}, {5, 80}, {99, 70}, {3, 20}, {4, 60000}, {6, 5}, {7, 1}, {3, 1});
    TABLE(MAY, 51, {3, 1}, {1, 2});
    row(100, 50, 0);
    put32(row(101, 50, 0) + 0x10, 51);
    put32(row(102, 50, 0) + 0x28, 3);
    for (int i = 0; i < 40; i++) {
        snprintf(made[i], sizeof made[i], "Item %04d", i), item_names[100 + i] = made[i];
        snprintf(wide[i], sizeof wide[i], "\xE3\x82\xA2\xE3\x82\xA4%d\xE3\x82\xA6", i), item_names[200 + i] = wide[i];
    }
    uint32_t many[40][3] = {0}, many_wide[40][3] = {0};
    for (uint32_t i = 0; i < 40; i++)  /* the last one in the table is the likeliest */
        many[i][0] = 100 + i, many_wide[i][0] = 200 + i, many[i][1] = many_wide[i][1] = 1 + i;
    table(MAY, 52, many, 40), table(MAY, 53, many_wide, 40);
    row(103, 52, 0), row(104, 53, 0);
    for (int i = 0; i < 33; i++) strcat(long_name, "\xE3\x82\xA2");
    item_names[300] = long_name;  /* 99 bytes: whole in gives, cut at a character as the name */
    TABLE(MAY, 54, {300, 9}, {1, 5});
    row(105, 54, 0);
    put32(row(106, 54, 0) + 0x28, 300);
    read_all();
    SAME(ark(100)->gives, "Bread, Candle, Medal, Read, Can");
    SAME(ark(100)->name, "Bread, Candle");  /* two items are called Bread */
    SAME(ark(101)->gives, "Medal, Candle");
    SAME(ark(102)->gives, "Bread, Candle, Medal, Read, Can");
    char want[1024] = "";
    for (int i = 39; i > 39 - 29; i--) strcat(strcat(want, *want ? ", " : ""), made[i]);  /* 29 * 11 - 2 = 317 */
    SAME(ark(103)->gives, want);
    *want = 0;
    for (int i = 39; i >= 0 && strlen(want) + 2 + strlen(wide[i]) < ARK_GIVES_MAX; i--)
        strcat(strcat(want, *want ? ", " : ""), wide[i]);
    SAME(ark(104)->gives, want);
    snprintf(want, sizeof want, "%s, Medal", long_name);
    SAME(ark(105)->gives, want), SAME(ark(106)->gives, want);
    long_name[63] = 0;
    SAME(ark(105)->name, long_name), SAME(ark(106)->name, long_name);
    for (int size = ARK_GIVES_MAX - 1; size <= ARK_GIVES_MAX; size++) {  /* the last size that fits, and the next */
        static char a[100], b[ARK_GIVES_MAX];
        memset(a, 'a', 99), memset(b, 0, sizeof b), memset(b, 'b', (size_t)size - 99 - 2);
        item_names[300] = a, item_names[1] = b;
        snprintf(want, sizeof want, size < ARK_GIVES_MAX ? "%s, %s" : "%s", a, b);
        read_all();
        SAME(ark(105)->gives, want);
    }
}

/* Each kind of prize, as the game draws it: what always comes, what may */
static void test_prizes(void) {
    static const char *const name[] = {"", "Medal", "Crown", "Bread", "Candle", "Crest", "Penny", "Star", "Plum", "Pear"};
    for (int i = 1; i < 10; i++) item_names[i] = name[i];
    uint32_t a = new_yokai("Alpha", 2, 4), none = new_yokai("Beta", 10, 1);
    battles[49][2] = 1, battles[48][2] = 2;
    TABLE(MAY, 50, {3, 10}, {4, 30});
    TABLE(FOOD, 50, {8, 20, 1}, {9, 20, 2});
    TABLE(COIN, 50, {6, 99}, {7, 1});
    TABLE(COIN, 51, {7, 1});
    TABLE(SOUL, 50, {0, 60, 0}, {0, 40, 1});
    TABLE(SPECIAL, 60, {2, 100});
    TABLE(SPECIAL, 50, {1, 100});
    TABLE(TRIBE, tribe_id[2], {5, 50});
    TABLE(TRIBE, 0x2ce33943, {1, 85}, {2, 15});
    draw(50, SPECIAL, 0, 0), draw(51, SPECIAL, 0, 1), draw(52, TRIBE, 0, 0), draw(52, MAY, 1, 3), draw(53, MAY, 2, 2);
    row(100, 50, a);                       /* a Yo-kai: its soul, no coins; the food it likes */
    row(101, 50, none);                    /* a tribe without an Ark of its own: as no tribe at all */
    put32(row(102, 50, 0) + 0x40, 2);      /* no Yo-kai: coins, no food */
    put32(row(103, 51, 0) + 0x14, 60);     /* a special prize that may not come */
    put32(row(104, 54, 0) + 0x14, 60);     /* one that does: nothing says how many */
    put32(row(105, 52, 0) + 0x10, 50);     /* no tribe's Ark drawn */
    put32(row(106, 50, a) + 0x1c, 51);     /* coins of its own: then no soul */
    put32(row(107, 54, a) + 0x18, 50);     /* a soul of its own table */
    put32(row(108, 53, 0) + 0x10, 50);
    TABLE(FOOD, 55, {8, 20, 1});
    row(109, 55, a);                       /* food comes with the items it may give: there are none */
    uint32_t bare = new_yokai("Alpha", 0, 0), lost = new_yokai("Alpha", 0, 0);
    put16(records[lost - 1] + 0x2e, -1);
    row(110, 56, bare), row(111, 56, lost);  /* the same words, but only one has a soul to give */
    TABLE(SOUL, 56, {0, 1, 0});
    read_all();
    is(100, ARK_YOKAI, "Alpha", "Crest", "Candle, Plum, Bread");
    is(101, ARK_YOKAI, "Beta", "", "Medal, Crown, Candle, Pear, Bread");
    is(102, ARK_TRIBE, "Crest", "Crest", "Candle, Bread, Penny, Star");
    is(103, ARK_PRIZE, "Crown", "Star", "Crown, Medal");
    is(104, ARK_PRIZE, "Crown", "Crown", "Medal, Crown");
    is(105, ARK_ITEMS, "Candle, Bread", "", "Candle, Bread");
    is(106, ARK_YOKAI, "Alpha", "Crest, Star", "Candle, Plum, Bread");
    is(107, ARK_YOKAI, "Alpha", "Crest", "");
    is(108, ARK_ITEMS, "Candle, Bread", "", "Medal, Crown, Candle, Bread");
    for (uint32_t n = 100; n <= 108; n++) CHECK(ark(n)->soul == (n == 100 || n == 101 || n == 107));
    is(109, ARK_YOKAI, "Alpha", "Crest", "");
    CHECK(ark(110)->soul && line(110)->count == 1 && !ark(111)->soul && line(111)->count == 1);
    SAME(LIST(.search = "crest plum"), "Alpha|Alpha");
}

static void test_markup(void) {
    static const char *const cases[][2] = {
        {"Al\\nBe", "Al Be"}, {"Al\nBe", "Al Be"}, {"\\nAl\\n", "Al"}, {"  Al  ", "Al"}, {"Al \\n Be", "Al Be"},
        {"[Al/be]Ce", "AlCe"}, {"[\xE6\xBC\xA2/\xE3\x81\x8B]A", "\xE6\xBC\xA2" "A"},
        {"[Al/b/c]", "Al"}, {"[/b]Al", "Al"},
        {"<x>Al</x>", "Al"}, {"Al <x> Be", "Al Be"}, {"[CR]Al[C]", "Al"}, {"Al[CG2]", "Al"}, {"[Al\\nBe/c]", "Al Be"},
        {"Al [Be", "Al [Be"}, {"Al <Be", "Al <Be"}, {"Al [Be [CR]Ce", "Al [Be Ce"}, {"Al]> Be", "Al]> Be"},
        {"A\\B\\", "A\\B\\"},
        {"Al\xFF" "Be", "Al"}, {"Al\xE3\x81", "Al"}, {"Al\xC0\xAF", "Al"}, {"Al\xED\xA0\x80", "Al"}, {"Al\x80", "Al"},
        {"Al\xF4\x90\x80\x80", "Al"}, {"Al\xF5\x80\x80\x80", "Al"}, {"Al\xE0\x80\x80", "Al"},
        {"Al\xF0\x9F\x98\x80", "Al\xF0\x9F\x98\x80"}, {"Jos\xC3\xA9", "Jos\xC3\xA9"},
        {"[CR]", "Spare"}, {"\xFF", "Spare"}, {" \\n ", "Spare"}, {"", "Spare"},
    };
    int n = (int)(sizeof cases / sizeof *cases);
    item_names[1] = "Spare";
    for (int i = 0; i < n; i++) put32(row(100 + (uint32_t)i, (uint32_t)i, new_yokai(cases[i][0], 0, 0)) + 0x28, 1);
    read_all();
    for (int i = 0; i < n; i++) SAME(ark(100 + (uint32_t)i)->name, cases[i][1]);
}

static void test_used(void) {
    uint32_t a = new_yokai("Alpha", 1, 1), b = new_yokai("Beta", 1, 1), c = new_yokai("Gamma", 1, 1);
    row(100, 0, a), row(101, 0, b), row(102, 0, c);
    row(103, 0, a)[0x44] = row(104, 0, b)[0x44] = row(105, 0, c)[0x44] = 1;
    use(100, 0, 0), use(101, 1, 3), use(102, 0, 999);  /* 101: in the list that isn't its own */
    use(103, 1, 299), use(104, 0, 5), use(105, 1, 0);
    read_all();
    CHECK(ark(100)->used && !ark(101)->used && ark(102)->used);
    CHECK(ark(103)->used && !ark(104)->used && ark(105)->used);
    CHECK(line(100)->left == 0 && line(101)->left == 1);
    SAME(LIST(.hide_used = 1), "Beta|Beta");
    SAME(LIST(.limit = ARK_LIMIT_ONCE), "Alpha|Beta|Gamma");
    CHECK(!got[0].ark.daily);
    SAME(LIST(.limit = ARK_LIMIT_DAILY, .hide_used = 1), "Beta");
    CHECK(got[0].ark.number == 104);
    /* the cheat: none is used up, and with it off again they are */
    uint32_t before = arks_changes();
    arks_unlimited(0, 1);
    CHECK(arks_changes() != before && ark(100)->used && !ark(103)->used && line(103)->left == line(103)->count);
    arks_unlimited(1, 1);
    CHECK(!ark(100)->used && !ark(102)->used && !ark(105)->used && ask((ArkQuery){.hide_used = 1}) == ask((ArkQuery){0}));
    arks_unlimited(0, 0);
    CHECK(ark(100)->used && ark(103)->used);
}

static void test_lines(void) {
    uint32_t a = new_yokai("Alpha", 1, 1), twin = new_yokai("Alpha", 1, 1), b = new_yokai("Beta", 1, 1);
    row(302, 50, a), row(100, 50, a), row(101, 50, a);  /* not in the order of their numbers */
    put32(rows[1] + 0x20, 7), rows[2][0x45] = 1;        /* fields we don't read */
    row(303, 50, twin);                                 /* shows the same */
    row(104, 51, a);                                    /* gives something else */
    put32(row(105, 50, a) + 0x10, 50);
    row(106, 50, a)[0x44] = 1;
    put32(row(200, 0, b) + 4, 204);  /* 200 to 204 */
    row(202, 0, a);                  /* taken already */
    put32(row(210, 1, b) + 4, 9);    /* ends before it starts: one */
    CHECK(read_all() == 13);
    CHECK(ask((ArkQuery){0}) == 6);
    CHECK(line(100)->count == 4 && line(100)->left == 4 && !ark(100)->used);
    CHECK(line(104)->count == 1 && line(105)->count == 1 && line(106)->count == 1);
    CHECK(line(200)->count == 5 && line(200)->left == 5 && line(210)->count == 1);

    use(100, 0, 0), use(101, 0, 1), use(201, 0, 2);
    read_all();
    CHECK(line(302)->count == 4 && line(302)->left == 2 && !ark(302)->used);
    CHECK(line(200)->count == 5 && line(200)->left == 4);
    SAME(LIST(0), "Alpha|Alpha|Alpha|Alpha|Beta|Beta");
    CHECK(got[0].ark.number == 302);  /* still first of its name: by the line's lowest number */
    use(302, 0, 3), use(303, 0, 4);
    read_all();
    CHECK(line(100)->count == 4 && line(100)->left == 0 && ark(100)->used);
    CHECK(ask((ArkQuery){.hide_used = 1}) == 5);
}

static void test_search(void) {
    item_names[1] = "Red Crest", item_names[2] = "Caf\xC3\xA9 Bread", item_names[3] = "Candle";
    item_names[4] = "\xE3\x82\xA2\xE3\x82\xA4\xE3\x82\xA6";
    TABLE(TRIBE, tribe_id[1], {1, 1});
    TABLE(MAY, 50, {2, 5}, {3, 4});
    TABLE(MAY, 51, {4, 1});
    row(100, 50, new_yokai("Alpha One", 1, 1));
    row(101, 51, new_yokai("\xC3\x81lpha Two", 2, 1));
    row(102, 0, new_yokai("Stra\xC3\x9F" "e \xC5\x92" "dip", 1, 1));
    row(103, 0, new_yokai("\xE3\x82\xAB\xE3\x82\xAD\xE3\x82\xAF", 0, 1));
    read_all();
    SAME(LIST(.search = NULL), "Alpha One|\xC3\x81lpha Two|Stra\xC3\x9F" "e \xC5\x92" "dip|"
                               "\xE3\x82\xAB\xE3\x82\xAD\xE3\x82\xAF");
    CHECK(ask((ArkQuery){.search = ""}) == 4 && ask((ArkQuery){.search = " \xE3\x80\x80 "}) == 4);
    SAME(LIST(.search = "alpha"), "Alpha One|\xC3\x81lpha Two");
    SAME(LIST(.search = "\xC3\xA1LPH\xC3\x83"), "Alpha One|\xC3\x81lpha Two");
    SAME(LIST(.search = "  two   ALPHA "), "\xC3\x81lpha Two");
    SAME(LIST(.search = "two\xE3\x80\x80" "alpha"), "\xC3\x81lpha Two");
    SAME(LIST(.search = "one two"), "");
    SAME(LIST(.search = "crest"), "Alpha One|Stra\xC3\x9F" "e \xC5\x92" "dip");
    SAME(LIST(.search = "red one"), "Alpha One");
    SAME(LIST(.search = "cafe"), "Alpha One");
    SAME(LIST(.search = "candle alpha crest"), "Alpha One");
    SAME(LIST(.search = "onered"), "");
    SAME(LIST(.search = "STRASSE oedip"), "Stra\xC3\x9F" "e \xC5\x92" "dip");
    SAME(LIST(.search = "\xE3\x82\xAD\xE3\x82\xAF"), "\xE3\x82\xAB\xE3\x82\xAD\xE3\x82\xAF");
    SAME(LIST(.search = "\xE3\x82\xA4"), "\xC3\x81lpha Two");
    SAME(LIST(.search = "alpha", .tribe = 2), "\xC3\x81lpha Two");
    static char huge[5000];
    memset(huge, 'a', sizeof huge - 1);
    SAME(LIST(.search = huge), "");
    for (size_t i = 1; i < sizeof huge - 1; i += 2) huge[i] = ' ';
    CHECK(ask((ArkQuery){.search = huge}) == 3);  /* "a a a a ..." */
}

static void test_sorts_and_filters(void) {
    row(109, 1, 0);  /* no name */
    row(100, 0, new_yokai("beta", 3, 1)), row(101, 0, new_yokai("Alpha", 0, 6));
    row(102, 0, new_yokai("\xC3\x89psilon", 1, 0)), row(103, 0, new_yokai("Zeta", 1, 6));
    row(104, 0, new_yokai("Delta", 6, 1)), row(105, 0, new_yokai("Alphabet", 3, 3));
    row(107, 0, new_yokai("eta", 6, 6)), row(106, 0, new_yokai("Eta", 6, 6));  /* the same name: by number */
    read_all();
    SAME(LIST(.sort = ARK_SORT_NAME), "Alpha|Alphabet|beta|Delta|\xC3\x89psilon|Eta|eta|Zeta|-");
    SAME(LIST(.sort = ARK_SORT_TRIBE), "\xC3\x89psilon|Zeta|Alphabet|beta|Delta|Eta|eta|Alpha|-");
    SAME(LIST(.sort = ARK_SORT_RANK), "Alpha|Eta|eta|Zeta|Alphabet|beta|Delta|\xC3\x89psilon|-");
    SAME(LIST(.sort = 99), "Alpha|Alphabet|beta|Delta|\xC3\x89psilon|Eta|eta|Zeta|-");
    SAME(LIST(.tribe = 6), "Delta|Eta|eta");
    SAME(LIST(.rank = 6), "Alpha|Eta|eta|Zeta");
    SAME(LIST(.tribe = 6, .rank = 6, .sort = ARK_SORT_RANK), "Eta|eta");
    SAME(LIST(.tribe = 2), "");
    CHECK(arks_lines(NULL, 0, got, ARKS_MAX) == 9);
}

static void test_paging(void) {
    static char made[10][16];
    for (int i = 0; i < 10; i++) {
        snprintf(made[i], sizeof made[i], "Name %d", i);
        row(100 + (uint32_t)i, 0, new_yokai(made[i], 1, i & 1));
    }
    read_all();
    ArkQuery q = {0};
    memset(got, 0, sizeof got);
    CHECK(arks_lines(&q, 3, got, 4) == 10);
    CHECK(got[0].ark.number == 103 && got[3].ark.number == 106 && !got[4].ark.number);
    memset(got, 0, sizeof got);
    CHECK(arks_lines(&q, 8, got, 4) == 10 && got[1].ark.number == 109 && !got[2].ark.number);
    memset(got, 0, sizeof got);
    CHECK(arks_lines(&q, 10, got, 4) == 10 && arks_lines(&q, 0, got, 0) == 10 && arks_lines(&q, 0, got, -1) == 10);
    CHECK(!got[0].ark.number);
    CHECK(arks_lines(&q, -5, got, 1) == 10 && got[0].ark.number == 100 && !got[1].ark.number);
    CHECK(arks_lines(&q, 0, NULL, 0) == 10);
    q.rank = 1;
    CHECK(arks_lines(&q, 1, got, 1) == 5 && got[0].ark.number == 103);
}

static void test_nothing_there(void) {
    char t[ARK_TRIBE_MAX] = "x";
    uint32_t before = arks_changes();
    CHECK(arks_count() == 0 && ask((ArkQuery){0}) == 0);  /* not read yet */
    arks_tribe_name(1, t), SAME(t, "");
    CHECK(arks_read(NULL, NULL, NULL, NULL) == 0 && arks_changes() != before);
    before = arks_changes();
    CHECK(arks_read(config, yokai, used, &names) == 0 && arks_changes() != before);  /* objects full of zeros */
    before = arks_changes();
    item_names[1] = "Medal", item_names[2] = "Bread";
    TABLE(MAY, 50, {2, 1});
    put32(row(100, 50, new_yokai("Alpha", 1, 1)) + 0x28, 1);
    CHECK(read_all() == 1 && arks_count() == 1 && arks_changes() != before);
    SAME(LIST(0), "Alpha");
    CHECK(arks_read(config, NULL, NULL, &names) == 1);
    SAME(LIST(0), "Alpha");
    SAME(got[0].ark.always, "Bread");
    CHECK(!got[0].ark.tribe && !got[0].ark.used);
    CHECK(arks_read(config, yokai, used, NULL) == 1);
    SAME(LIST(0), "-");
    const ArkNames neither = {NULL, NULL, NULL};
    CHECK(arks_read(config, yokai, used, &neither) == 1);
    put_list(tables[MAY][0] + 8, NULL, 5);  /* a length without a list, and the other way around */
    put_list(yokai + 0x60, NULL, 5);
    CHECK(arks_read(config, yokai, used, &names) == 1);
    SAME(ark(100)->always, ""), CHECK(!ark(100)->rank);
    put_list(infos[MAY] + 8, NULL, 5), put_list(yokai + 0x40, NULL, 5);
    CHECK(arks_read(config, yokai, used, &names) == 1);
    put_list(config + 0x60, infos, -1), put_list(yokai + 0x40, records, -3);
    CHECK(arks_read(config, yokai, used, &names) == 1);
    put_list(config + 0x60, NULL, 3);
    CHECK(arks_read(config, yokai, used, &names) == 1);
    put_list(config + 0x40, rows, -1);
    CHECK(arks_read(config, yokai, used, &names) == 0);
    put_list(config + 0x40, NULL, 3);
    CHECK(arks_read(config, yokai, used, &names) == 0 && arks_count() == 0 && ask((ArkQuery){0}) == 0);
}

/* Lengths that say more than there is: nothing past the limits is read (an address sanitizer sees it if it is) */
static void test_limits(void) {
    enum { HUGE_N = 0x7fffffff };
    uint8_t *many = calloc(ARKS_MAX, 0x48), *tab = calloc(64, 0x18), *its = calloc(4096, 8);
    item_names[1] = "Medal", item_names[2] = "Bread";
    for (uint32_t i = 0; i < ARKS_MAX; i++) put32(many + i * 0x48, 5000 - i), put32(many + i * 0x48 + 4, 5000 - i);
    for (uint32_t i = 0; i < ARKS_MAX; i++) put32(many + i * 0x48 + 8, 50);
    for (uint32_t i = 0; i < 64; i++) put32(tab + i * 0x18, i == 63 ? 50 : 100 + i);
    put_list(tab + 63 * 0x18 + 8, its, HUGE_N);
    put32(its + 4095 * 8, 1), put16(its + 4095 * 8 + 6, 3);
    put32(its, 2), put16(its + 6, 1);
    read_all();
    put_list(config + 0x40, many, HUGE_N), put_list(infos[MAY] + 8, tab, HUGE_N);
    CHECK(arks_read(config, yokai, used, &names) == ARKS_MAX);
    CHECK(ask((ArkQuery){0}) == 1 && got[0].count == ARKS_MAX && got[0].ark.number == 5001 - ARKS_MAX);
    SAME(got[0].ark.gives, "Medal, Bread");
    for (uint32_t i = 0; i < ARKS_MAX; i++) put32(many + i * 0x48 + 8, 1000 + i);  /* a line each */
    CHECK(arks_read(config, yokai, used, &names) == ARKS_MAX && ask((ArkQuery){0}) == ARKS_MAX);

    put32(row(0, 1, 0) + 4, 0xffffffffu);  /* every number there is */
    row(5, 2, 0);
    CHECK(read_all() == ARKS_MAX && ask((ArkQuery){0}) == 1);
    put32(rows[0], 0xfffffffeu);
    CHECK(read_all() == 3);
    free(many), free(tab), free(its);
}

static int by_value(const void *a, const void *b) {
    uint64_t x, y;
    memcpy(&x, a, 8), memcpy(&y, b, 8);
    return (x > y) - (x < y);
}
static void test_uid(void) {
    enum { N = 300000 };
    uint64_t *all = malloc(N * sizeof *all);
    for (uint32_t i = 0; i < N; i++) {  /* from 0 up, every 65536 up, and the top */
        uint8_t u[8], again[8];
        uint32_t number = i < 200000 ? i : i < 260000 ? (i - 200000 + 4) << 16 : 0u - (i - 260000 + 1);
        ark_uid(number, u), ark_uid(number, again);
        if (!u[0] || u[0] == 4 || u[0] == 8 || u[7] || memcmp(u, again, 8)) bad++;
        memcpy(&all[i], u, 8);
    }
    qsort(all, N, sizeof *all, by_value);
    for (int i = 1; i < N; i++) bad += all[i] == all[i - 1];
    free(all);
}

/* The page asks while the game's thread reads again: an answer is from one list, never from both */
static int stop, asked, mixed;
static void page(void *arg) {
    static ArkLine l[100];
    (void)arg;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        int n = arks_lines(NULL, 0, l, 100);
        if (n != 60) mixed++;
        for (int i = 1; i < n && i < 100; i++) mixed += l[i].ark.daily != l[0].ark.daily;
        __atomic_add_fetch(&asked, 1, __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&stop, 2, __ATOMIC_RELEASE);
}
static void test_threads(void) {
    for (uint32_t i = 0; i < 60; i++) row(100 + i, i, 0);
    read_all();
    CHECK(!host_thread_start(page, NULL, 0));
    for (int k = 0; k < 20 || __atomic_load_n(&asked, __ATOMIC_ACQUIRE) < 50; k++) {
        for (int i = 0; i < 60; i++) rows[i][0x44] = (uint8_t)(k & 1);
        read_all();
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&stop, __ATOMIC_ACQUIRE) != 2) host_yield();
    CHECK(!mixed);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } tests[] = {
        {"names", test_names}, {"tribe_names", test_tribe_names}, {"tribe_rank_daily", test_tribe_rank_daily}, {"gives", test_gives},
        {"prizes", test_prizes},
        {"markup", test_markup}, {"used", test_used}, {"lines", test_lines}, {"search", test_search},
        {"sorts_and_filters", test_sorts_and_filters}, {"paging", test_paging}, {"nothing_there", test_nothing_there},
        {"limits", test_limits}, {"uid", test_uid}, {"threads", test_threads},
    };
    int ran = 0;  /* one test a run: each starts with nothing read */
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++)
        if (argc == 2 && !strcmp(argv[1], tests[i].name)) tests[i].run(), ran++;
    puts(!ran ? "no such test" : bad ? "fail" : "ok");
    return !ran || bad;
}
"""


class ArksTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        t, rt = Path(tmp.name), RUNTIME / "src"
        (t / "drv.c").write_text(DRIVER, encoding="utf-8")
        cls.exe = t / "arks.exe"
        tribes = ",".join(f"{zlib.crc32(str(k).encode())}u" for k in range(1, 7))
        subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-Wno-missing-field-initializers", *([] if sys.platform == "win32" else ["-D_GNU_SOURCE"]),
                        f"-DTRIBE_IDS={tribes}", f"-I{RUNTIME / 'include'}", f"-I{rt}", "-o", str(cls.exe),
                        str(t / "drv.c"), str(rt / "arks.c"), str(rt / "host.c"), "-pthread",
                        *(["-lwinmm"] if sys.platform == "win32" else [])], check=True)

    def run_driver(self, name: str) -> str:
        got = subprocess.run([str(self.exe), name], capture_output=True, text=True, encoding="utf-8", errors="replace",
                             timeout=60)
        self.assertEqual(got.stdout.strip().splitlines()[-1:], ["ok"], got.stdout + got.stderr[-2000:])
        return got.stderr

    def test_names_by_priority(self):
        log = self.run_driver("names")
        self.assertEqual(log.strip(), "yw4: arks: 9 read, 9 lines, 0 used")  # and no names in it

    def test_tribe_names(self):
        self.run_driver("tribe_names")

    def test_tribe_rank_daily(self):
        self.run_driver("tribe_rank_daily")

    def test_gives_likeliest_first_and_whole_names(self):
        self.run_driver("gives")

    def test_prizes_as_the_game_draws_them(self):
        self.run_driver("prizes")

    def test_markup_and_broken_names(self):
        self.run_driver("markup")

    def test_used_from_the_right_list(self):
        self.run_driver("used")

    def test_equal_arks_are_one_line(self):
        self.run_driver("lines")

    def test_search(self):
        self.run_driver("search")

    def test_sorts_and_filters(self):
        self.run_driver("sorts_and_filters")

    def test_paging(self):
        self.run_driver("paging")

    def test_nothing_there(self):
        self.run_driver("nothing_there")

    def test_limits(self):
        self.run_driver("limits")

    def test_uid(self):
        self.run_driver("uid")

    def test_threads(self):
        self.run_driver("threads")


if __name__ == "__main__":
    unittest.main()
