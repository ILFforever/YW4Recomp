/* The Arks Ark Scan knows (arks.h): a copy of the game's own table, and the Virtual Ark page's search and order.
 *
 * What is read (little endian; a list is a pointer, then 8 bytes on its i32 length; any pointer may be NULL):
 *   config  +0x40 the rows, one for each tag number (ROW_*); +0x60 the kinds of prizes (KIND_*), each with its tables,
 *           a table an ID and its items, an item an ID, a u16 and a weight; +0xa0 the groups of rows, each with how many
 *           prizes of a kind are drawn: numbers and their weights, one without them
 *   yokai   +0x40 the Yo-kai: an ID and where its battle row is, +0x60 the battle rows, with the tribe, the rank and the
 *           food it likes
 *   used    the save's lists of used tags, 8 bytes each (ark_uid): +0x08 the Arks that work once, +0x1f48 once a day
 *
 * What an Ark gives is worked out as the game's own draw does it (f_724e30; describe), and the gift of the first time
 * (f_7270a0).
 *
 * The game's thread builds a whole new list next to the one shown, asking the game for names without the lock, and
 * only the change from one to the other is under it. The groups, the search text and the three orders are made then
 * too: the page asks for its lines on each redraw. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arks.h"
#include "host.h"

enum {
    LIST_A = 0x40, LIST_B = 0x60, LIST_COUNTS = 0xa0,  /* config's and yokai's lists */
    ROW_SIZE = 0x48, ROW_FIRST = 0x00, ROW_LAST = 0x04, ROW_GROUP = 0x08, ROW_YOKAI = 0x0c, ROW_MAY = 0x10,
    ROW_SPECIAL = 0x14, ROW_SOUL = 0x18, ROW_COIN = 0x1c, ROW_GIFT = 0x28, ROW_TRIBE = 0x40,
    ROW_DAILY = 0x44,
    INFO_SIZE = 0x18, TABLE_SIZE = 0x18, INNER_LIST = 0x08,  /* an info's tables, a table's items */
    ITEM_SIZE = 8, ITEM_FOOD = 4, ITEM_WEIGHT = 6, COUNT_WEIGHT = 4,
    KIND_MAY = 1, KIND_TRIBE = 2, KIND_COIN = 3, KIND_SOUL = 4, KIND_SPECIAL = 5, KIND_FOOD = 7,  /* 6: nfc.c's flag */
    NO_TRIBE = 0x2ce33943,  /* KIND_TRIBE's table for Arks without a tribe */
    YOKAI_SIZE = 0x38, YOKAI_BATTLE = 0x2e, BATTLE_SIZE = 0x14, BATTLE_FOOD = 2, BATTLE_TRIBE = 4,
    BATTLE_RANK = 5,
    USED_ONCE = 0x08, USED_ONCE_MAX = 1000, USED_DAILY = 0x1f48, USED_DAILY_MAX = 300, UID_SIZE = 8,
    /* No list is read past these, whatever its length says */
    INFOS_MAX = 64, TABLES_MAX = 64, ITEMS_MAX = 4096, YOKAI_MAX = 0x10000, BATTLES_MAX = 0x8000,
    RAW_NAME_MAX = 1024, SEARCH_MAX = 1024,
};

/* What a row says, apart from its numbers: rows with the same are the same line */
typedef struct {
    uint32_t group, may, special, soul, coin, gift;  /* in this order: same_line */
    uint32_t yokai, tribe, daily;
} RowKey;

typedef struct {
    ArkLine line;
    uint32_t first;  /* its lowest number, used or not: a line keeps its place when one is used */
    RowKey key;
    /* as fold makes them: to search and sort */
    char name[ARK_NAME_MAX], first_time[ARK_NAME_MAX], always[ARK_GIVES_MAX], gives[ARK_GIVES_MAX];
} Line;

typedef struct {
    int count, nlines;
    Line lines[ARKS_MAX];
    const Line *order[ARK_SORTS][ARKS_MAX];
    char tribe[ARK_TRIBES + 1][ARK_NAME_MAX], tribe_fold[ARK_TRIBES + 1][ARK_NAME_MAX];  /* 0: none, "" */
    size_t tribe_end;  /* how many bytes at their end all the tribes' names share */
    size_t tribe_start;  /* and at their start (the Japanese names: the word for an Ark comes first) */
} ArkList;

static HostLock lock = HOST_LOCK_INIT;
static ArkList lists[2];
static int shown;  /* under lock: lists[shown] is the page's, the other one arks_read's */
static uint32_t changes;

uint32_t arks_changes(void) { return __atomic_load_n(&changes, __ATOMIC_ACQUIRE); }

/* ---- The game's memory */
static uint16_t get16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}
static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

typedef struct {
    const uint8_t *p;
    int n;
} List;

static List list_at(const uint8_t *object, int offset, int max) {
    List l = {NULL, 0};
    if (!object) return l;
    uint64_t p;
    memcpy(&p, object + offset, 8);
    int32_t n = (int32_t)get32(object + offset + 8);
    if (p && n > 0) l.p = (const uint8_t *)(uintptr_t)p, l.n = n < max ? n : max;
    return l;
}

/* The items of a prize table */
static List table_items(const uint8_t *config, uint32_t kind, uint32_t id) {
    List infos = list_at(config, LIST_B, INFOS_MAX), none = {NULL, 0};
    for (int i = 0; i < infos.n; i++) {
        const uint8_t *info = infos.p + i * INFO_SIZE;
        if (get32(info) != kind) continue;
        List tables = list_at(info, INNER_LIST, TABLES_MAX);
        for (int k = 0; k < tables.n; k++) {
            const uint8_t *table = tables.p + k * TABLE_SIZE;
            if (get32(table) == id) return list_at(table, INNER_LIST, ITEMS_MAX);
        }
    }
    return none;
}

/* How many prizes of a kind the Arks of a group draw: the fewest and the most */
static void draws(const uint8_t *config, uint32_t group, uint32_t kind, uint32_t *min, uint32_t *max) {
    *min = *max = 1;
    List groups = list_at(config, LIST_COUNTS, TABLES_MAX);
    for (int i = 0; i < groups.n; i++) {
        if (get32(groups.p + i * TABLE_SIZE) != group) continue;
        List kinds = list_at(groups.p + i * TABLE_SIZE, INNER_LIST, INFOS_MAX);
        for (int k = 0; k < kinds.n; k++) {
            if (get32(kinds.p + k * INFO_SIZE) != kind) continue;
            List counts = list_at(kinds.p + k * INFO_SIZE, INNER_LIST, ITEMS_MAX);
            int any = 0;
            for (int m = 0; m < counts.n; m++) {
                uint32_t v = get32(counts.p + m * ITEM_SIZE);
                if (!get32(counts.p + m * ITEM_SIZE + COUNT_WEIGHT)) continue;
                *min = any && *min < v ? *min : v, *max = any && *max > v ? *max : v, any = 1;
            }
        }
        return;
    }
}

/* A Yo-kai's battle row (tribe, rank, food), or NULL */
static const uint8_t *battle_row(const uint8_t *yokai, uint32_t id) {
    List all = list_at(yokai, LIST_A, YOKAI_MAX), battles = list_at(yokai, LIST_B, BATTLES_MAX);
    for (int i = 0; id && i < all.n; i++) {
        const uint8_t *r = all.p + i * YOKAI_SIZE;
        if (get32(r) != id) continue;
        int at = (int16_t)get16(r + YOKAI_BATTLE);
        return at < 0 || at >= battles.n ? NULL : battles.p + at * BATTLE_SIZE;
    }
    return NULL;
}

void ark_uid(uint32_t number, uint8_t uid[8]) {
    const uint8_t u[8] = {'Y', 'W', '4', (uint8_t)(number >> 24), (uint8_t)(number >> 16), (uint8_t)(number >> 8),
                          (uint8_t)number, 0};
    memcpy(uid, u, 8);
}

static int is_used(const uint8_t *used, uint32_t number, int daily) {
    if (!used) return 0;
    uint8_t uid[8];
    ark_uid(number, uid);
    const uint8_t *p = used + (daily ? USED_DAILY : USED_ONCE);
    for (int i = 0, n = daily ? USED_DAILY_MAX : USED_ONCE_MAX; i < n; i++)
        if (!memcmp(p + i * UID_SIZE, uid, UID_SIZE)) return 1;
    return 0;
}

/* The CRC-32 of a tribe's number as text: its KIND_TRIBE table */
static uint32_t tribe_table(uint32_t tribe) {
    char text[12];
    snprintf(text, sizeof text, "%u", (unsigned)tribe);
    uint32_t c = 0xffffffffu;
    for (const char *p = text; *p; p++) {
        c ^= (uint8_t)*p;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

/* ---- Names */

/* How many bytes the UTF-8 character at s has; 0: none there, or a broken one (never reads past a zero) */
static size_t utf8_char(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (!p[0]) return 0;
    if (p[0] < 0x80) return 1;
    size_t n = p[0] >= 0xf0 ? 4 : p[0] >= 0xe0 ? 3 : 2;
    /* C0, C1 and F5 up start nothing; after E0, ED, F0 and F4 not every second byte is a character */
    if (p[0] < 0xc2 || p[0] > 0xf4) return 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] > 0x9f) || (p[0] == 0xf0 && p[1] < 0x90) ||
        (p[0] == 0xf4 && p[1] > 0x8f))
        return 0;
    for (size_t i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80) return 0;
    return n;
}

/* Copies what fits, cut at a whole character */
static void clip(char *out, size_t size, const char *s) {
    size_t n = 0, k;
    while ((k = utf8_char(s + n)) && n + k < size) n += k;
    memcpy(out, s, n);
    out[n] = 0;
}

/* The end of the [...] or <...> that starts at s[i], or 0: it isn't closed before the next one starts */
static size_t bracket_end(const char *s, size_t i, size_t len) {
    const char open = s[i], close = open == '[' ? ']' : '>';
    for (size_t e = i + 1; e < len && s[e] != open; e++)
        if (s[e] == close) return e;
    return 0;
}

/* A name without the game's markup: a line break is a space, [kanji/reading] the kanji, other [...] and <...> nothing.
 * Spaces at the ends go, and one is enough between words (a dropped <...> would leave two). */
static void clean(char *out, size_t size, const char *s) {
    size_t n = 0, len = 0, k, reading = 0, after = 0;
    while (len < RAW_NAME_MAX && (k = utf8_char(s + len))) len += k;
    for (size_t i = 0; i < len; i += k) {
        if (reading && i == reading) {
            i = after, reading = 0, k = 0;
            continue;
        }
        k = utf8_char(s + i);
        size_t end = s[i] == '[' || s[i] == '<' ? bracket_end(s, i, len) : 0;
        if (end) {
            size_t slash = i + 1;
            while (slash < end && s[slash] != '/') slash++;
            if (s[i] == '[' && slash < end) reading = slash, after = end + 1;  /* goes on inside, up to the slash */
            else k = end + 1 - i;
            continue;
        }
        int line_break = s[i] == '\\' && i + 1 < len && s[i + 1] == 'n';
        if (line_break) k = 2;
        if (line_break || (unsigned char)s[i] <= ' ') {
            if (n && out[n - 1] != ' ' && n + 1 < size) out[n++] = ' ';
            continue;
        }
        if (n + k >= size) break;
        memcpy(out + n, s + i, k);
        n += k;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static int item_name(const ArkNames *names, uint32_t id, char out[ARK_GIVES_MAX]) {
    const char *s = id && names && names->item ? names->item(names->ctx, id) : NULL;
    clean(out, ARK_GIVES_MAX, s ? s : "");
    return *out != 0;
}

/* Adds a name to "a, b, c". 1: added; 0: it is there already; -1: no room, and the list stays as it is */
static int add_name(char *list, size_t size, const char *name) {
    size_t n = strlen(list), k = strlen(name);
    for (const char *p = list; (p = strstr(p, name)); p++)
        if ((p == list || (p - list >= 2 && !memcmp(p - 2, ", ", 2))) && (!p[k] || !strncmp(p + k, ", ", 2))) return 0;
    if (!n) {
        clip(list, size, name);
        return 1;
    }
    if (n + 2 + k >= size) return -1;
    memcpy(list + n, ", ", 2);
    memcpy(list + n + 2, name, k + 1);
    return 1;
}

/* The plain letters of U+00C0..U+017F; capitals stand for two letters (pairs), '.' for a sign that is no letter */
static const char PLAIN[] =
    "aaaaaaAceeeeiiii" "dnooooo.ouuuuyTS"  /* U+00C0 */
    "aaaaaaAceeeeiiii" "dnooooo.ouuuuyTy"  /* U+00E0 */
    "aaaaaaccccccccdd" "ddeeeeeeeeeegggg"  /* U+0100 */
    "gggghhhhiiiiiiii" "iiIIjjkkklllllll"  /* U+0120 */
    "lllnnnnnnnnnoooo" "ooOOrrrrrrssssss"  /* U+0140 */
    "ssttttttuuuuuuuu" "uuuuwwyyyzzzzzzs"; /* U+0160 */
_Static_assert(sizeof PLAIN == 0x180 - 0xc0 + 1, "PLAIN: a letter for each of U+00C0..U+017F");

static const char *pair(char c) {
    return c == 'A' ? "ae" : c == 'O' ? "oe" : c == 'S' ? "ss" : c == 'I' ? "ij" : "th";
}

/* Small plain letters, to compare by: never longer than s, so the same size is enough for out */
void arks_fold(char *out, size_t size, const char *s) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char to[2] = {(char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)};
        size_t k = 1;
        if (*p >= 0xc3 && *p <= 0xc5 && (p[1] & 0xc0) == 0x80) {  /* two bytes, U+00C0..U+017F */
            char plain = PLAIN[((*p & 0x1f) << 6 | (p[1] & 0x3f)) - 0xc0];
            if (plain >= 'a') to[0] = plain;
            else memcpy(to, plain == '.' ? (const char *)p : pair(plain), 2), k = 2;
            p++;
        }
        if (n + k >= size) break;
        memcpy(out + n, to, k);
        n += k;
    }
    out[n] = 0;
}

/* ---- Reading */
typedef struct {
    uint32_t id;
    int weight, at;
} Item;

static int by_weight(const void *a, const void *b) {
    const Item *x = a, *y = b;
    return x->weight != y->weight ? y->weight - x->weight : x->at - y->at;
}

/* The names of some prizes, likeliest first: in `always` when there is one prize and it is always drawn, else in `gives`.
 * Returns 0 once there was no room in the list: a later name would look likelier than it is. */
static int add_prizes(const ArkNames *names, Ark *ark, Item *items, int n, int always, int room) {
    char s[ARK_GIVES_MAX];
    qsort(items, (size_t)n, sizeof *items, by_weight);
    for (int i = 0; i < n; i++) {
        if (!item_name(names, items[i].id, s)) continue;
        if (always && n == 1) add_name(ark->always, sizeof ark->always, s);
        else if (room) room = add_name(ark->gives, sizeof ark->gives, s) >= 0;
    }
    return room;
}

/* A table's items that can be drawn; food: only those a Yo-kai with this battle row likes */
static int drawable(List t, const uint8_t *food, Item *out, int n, int max) {
    for (int i = 0; i < t.n && n < max; i++) {
        const uint8_t *p = t.p + i * ITEM_SIZE;
        if (!get32(p) || !get16(p + ITEM_WEIGHT) || (food && get16(p + ITEM_FOOD) != food[BATTLE_FOOD])) continue;
        out[n++] = (Item){get32(p), get16(p + ITEM_WEIGHT), i};
    }
    return n;
}

/* The chance that an Ark of this group gives each of these items at least once: for each number of draws it may make, by how
 * likely that number is, one less the chance that every draw gives something else. An item two kinds give is one prize. */
static void add_chances(Ark *ark, const ArkNames *names, const uint8_t *config, uint32_t group, uint32_t kind,
                        const Item *items, int n) {
    List counts = {NULL, 0}, groups = list_at(config, LIST_COUNTS, TABLES_MAX);
    for (int i = 0; i < groups.n && !counts.n; i++) {
        if (get32(groups.p + i * TABLE_SIZE) != group) continue;
        List kinds = list_at(groups.p + i * TABLE_SIZE, INNER_LIST, INFOS_MAX);
        for (int k = 0; k < kinds.n; k++)
            if (get32(kinds.p + k * INFO_SIZE) == kind) counts = list_at(kinds.p + k * INFO_SIZE, INNER_LIST, ITEMS_MAX);
    }
    double all = 0;
    for (int i = 0; i < n; i++) all += items[i].weight;
    for (int i = 0; i < n && all > 0; i++) {
        double miss = 1 - items[i].weight / all, hit = 0, total = 0;
        for (int m = 0; m < counts.n; m++) {
            uint32_t v = get32(counts.p + m * ITEM_SIZE), weight = get32(counts.p + m * ITEM_SIZE + COUNT_WEIGHT);
            if (v > 64) continue;
            double none = 1;
            while (v--) none *= miss;
            hit += weight * (1 - none), total += weight;
        }
        double chance = total > 0 ? hit / total : 1 - miss;  /* no numbers: one draw (draws) */
        if (chance <= 0) continue;
        int at = 0;
        while (at < ark->nprizes && ark->prize[at].id != items[i].id) at++;
        if (at < ark->nprizes) {
            ark->prize[at].chance = (float)(1 - (1 - ark->prize[at].chance) * (1 - chance));
            continue;
        }
        char s[ARK_GIVES_MAX];
        if (at == ARK_PRIZES_MAX || !item_name(names, items[i].id, s)) continue;
        ArkPrize *p = &ark->prize[ark->nprizes++];
        p->id = items[i].id, p->chance = (float)chance;
        clip(p->name, sizeof p->name, s);
    }
}
static int by_chance(const void *a, const void *b) {
    const ArkPrize *x = a, *y = b;
    return x->chance != y->chance ? (x->chance < y->chance ? 1 : -1) : (x->id > y->id) - (x->id < y->id);
}

/* What an Ark is, from its row: all but its number. The prizes are the game's draw without the chance (f_724e30). */
static void describe(ArkList *l, const uint8_t *config, const uint8_t *yokai, const ArkNames *names, const RowKey *key,
                     Ark *ark) {
    static Item items[ITEMS_MAX];
    enum { MAX = ITEMS_MAX };
    char s[ARK_GIVES_MAX], likeliest[ARK_NAME_MAX] = "";
    const uint8_t *battle = battle_row(yokai, key->yokai);
    uint32_t tribe = key->tribe ? key->tribe : battle ? battle[BATTLE_TRIBE] : 0, rank = battle ? battle[BATTLE_RANK] : 0;
    uint32_t min, max;
    int room = 1, n;
    memset(ark, 0, sizeof *ark);
    ark->tribe = (uint8_t)(tribe <= ARK_TRIBES ? tribe : 0);
    ark->rank = (uint8_t)(rank <= ARK_RANKS ? rank : 0);
    ark->daily = (uint8_t)key->daily;

    /* its Yo-kai's soul, under ID 0; who has one gets no coins, unless the row says which */
    int soul = key->soul || (battle && !key->coin);
    List t = table_items(config, KIND_SOUL, key->soul ? key->soul : key->group);
    for (int i = 0; soul && key->yokai && i < t.n; i++)
        if (!get32(t.p + i * ITEM_SIZE) && get16(t.p + i * ITEM_SIZE + ITEM_WEIGHT)) ark->soul = 1;
    if (ark->soul) ark->prize[ark->nprizes++].chance = 1;

    draws(config, key->group, KIND_SPECIAL, &min, &max);
    List special = table_items(config, KIND_SPECIAL, key->special ? key->special : key->group);
    n = max ? drawable(special, NULL, items, 0, MAX) : 0;
    add_chances(ark, names, config, key->group, KIND_SPECIAL, items, n);
    room = add_prizes(names, ark, items, n, min > 0, room);

    draws(config, key->group, KIND_TRIBE, &min, &max);
    t = table_items(config, KIND_TRIBE, tribe_table(tribe));
    if (!t.n) t = table_items(config, KIND_TRIBE, NO_TRIBE);
    n = max ? drawable(t, NULL, items, 0, MAX) : 0;
    add_chances(ark, names, config, key->group, KIND_TRIBE, items, n);
    room = add_prizes(names, ark, items, n, min > 0, room);

    draws(config, key->group, KIND_MAY, &min, &max);
    t = table_items(config, KIND_MAY, key->may ? key->may : key->group);
    n = drawable(t, NULL, items, 0, MAX);
    qsort(items, (size_t)n, sizeof *items, by_weight);
    for (int i = 0, named = 0; i < n && named < 2; i++) {
        if (!item_name(names, items[i].id, s)) continue;
        int added = add_name(likeliest, sizeof likeliest, s);
        named = added < 0 ? 2 : named + added;
    }
    if (battle && n) n = drawable(table_items(config, KIND_FOOD, key->group), battle, items, n, MAX);
    add_chances(ark, names, config, key->group, KIND_MAY, items, max ? n : 0);
    room = add_prizes(names, ark, items, max ? n : 0, min > 0, room);

    draws(config, key->group, KIND_COIN, &min, &max);
    t = table_items(config, KIND_COIN, key->coin ? key->coin : key->group);
    n = max && !soul ? drawable(t, NULL, items, 0, MAX) : 0;
    add_chances(ark, names, config, key->group, KIND_COIN, items, n);
    add_prizes(names, ark, items, n, min > 0, room);

    /* its name: the Yo-kai, the gift of the first time (the item the toy is), the special prize, the tribe's Ark */
    char prize[ARK_GIVES_MAX] = "";
    if (item_name(names, key->gift, prize)) clip(ark->first_time, sizeof ark->first_time, prize), ark->own = key->gift;
    else if (key->special)
        for (int i = 0; i < special.n && !*prize; i++)
            if (item_name(names, get32(special.p + i * ITEM_SIZE), prize)) ark->own = get32(special.p + i * ITEM_SIZE);
    ark->yokai = key->yokai;
    qsort(ark->prize, (size_t)ark->nprizes, sizeof *ark->prize, by_chance);
    const char *y = key->yokai && names && names->yokai ? names->yokai(names->ctx, key->yokai) : NULL;
    clean(ark->name, sizeof ark->name, y ? y : "");
    if (*ark->name) ark->kind = ARK_YOKAI;
    else if (*prize) ark->kind = ARK_PRIZE, clip(ark->name, sizeof ark->name, prize);
    else if (*l->tribe[ark->tribe]) ark->kind = ARK_TRIBE, clip(ark->name, sizeof ark->name, l->tribe[ark->tribe]);
    else ark->kind = ARK_ITEMS, clip(ark->name, sizeof ark->name, likeliest);
}

static int same_odds(const Ark *a, const Ark *b) {
    if (a->nprizes != b->nprizes) return 0;
    for (int i = 0; i < a->nprizes; i++) {
        float d = a->prize[i].chance - b->prize[i].chance;
        if (a->prize[i].id != b->prize[i].id || d > 0.0005f || d < -0.0005f) return 0;
    }
    return 1;
}

/* Would the page show the two the same? */
static int same_line(const Line *l, const RowKey *key, const Ark *a) {
    const Ark *b = &l->line.ark;
    return !memcmp(&l->key, key, offsetof(RowKey, yokai)) && a->kind == b->kind && a->tribe == b->tribe &&
           a->rank == b->rank && a->daily == b->daily && a->soul == b->soul && !strcmp(a->name, b->name) &&
           !strcmp(a->always, b->always) && !strcmp(a->gives, b->gives) && same_odds(a, b);
}

static Line *line_of(ArkList *l, const uint8_t *config, const uint8_t *yokai, const ArkNames *names,
                     const uint8_t *row) {
    RowKey key = {.group = get32(row + ROW_GROUP), .may = get32(row + ROW_MAY), .special = get32(row + ROW_SPECIAL),
                  .soul = get32(row + ROW_SOUL), .coin = get32(row + ROW_COIN), .gift = get32(row + ROW_GIFT),
                  .yokai = get32(row + ROW_YOKAI), .tribe = get32(row + ROW_TRIBE),
                  .daily = row[ROW_DAILY] == 1};
    for (int i = 0; i < l->nlines; i++)  /* the same row again: no need to ask the game for its names */
        if (!memcmp(&l->lines[i].key, &key, sizeof key)) return &l->lines[i];
    Ark ark;
    describe(l, config, yokai, names, &key, &ark);
    for (int i = 0; i < l->nlines; i++)
        if (same_line(&l->lines[i], &key, &ark)) return &l->lines[i];
    Line *r = &l->lines[l->nlines++];
    memset(r, 0, sizeof *r);
    r->line.ark = ark, r->key = key;
    arks_fold(r->name, sizeof r->name, ark.name);
    arks_fold(r->first_time, sizeof r->first_time, ark.first_time);
    arks_fold(r->always, sizeof r->always, ark.always);
    arks_fold(r->gives, sizeof r->gives, ark.gives);
    return r;
}

static int by_name(const void *a, const void *b) {
    const Line *x = *(const Line *const *)a, *y = *(const Line *const *)b;
    if (!*x->name != !*y->name) return !*x->name - !*y->name;  /* no name: last */
    int c = strcmp(x->name, y->name);
    return c ? c : (x->first > y->first) - (x->first < y->first);
}
static int by_tribe(const void *a, const void *b) {
    int x = (*(const Line *const *)a)->line.ark.tribe, y = (*(const Line *const *)b)->line.ark.tribe;
    return x != y ? (x ? x : ARK_TRIBES + 1) - (y ? y : ARK_TRIBES + 1) : by_name(a, b);
}
static int by_rank(const void *a, const void *b) {
    int x = (*(const Line *const *)a)->line.ark.rank, y = (*(const Line *const *)b)->line.ark.rank;
    return x != y ? y - x : by_name(a, b);
}

typedef struct {
    uint32_t number;
    int row;
} Tag;

static int by_number(const void *a, const void *b) {
    const Tag *x = a, *y = b;
    return x->number != y->number ? (x->number > y->number ? 1 : -1) : x->row - y->row;
}

/* The tribes' Arks are named for the tribe and then all alike (their word for an Ark): how long that common end is, whole
 * characters, 0 when a name would be empty without it. What is left is the tribe's own name, in any language. */
static size_t shared_end(const char names[ARK_TRIBES + 1][ARK_NAME_MAX]) {
    const char *a = names[1];
    size_t la = strlen(a), k = 0;
    for (int same = 1; same && k < la; k += (size_t)same)
        for (int t = 2; t <= ARK_TRIBES && same; t++) {
            size_t n = strlen(names[t]);
            same = k < n && names[t][n - 1 - k] == a[la - 1 - k];
        }
    while (k && ((uint8_t)a[la - k] & 0xc0) == 0x80) k--;  /* not from inside a character */
    for (int t = 1; t <= ARK_TRIBES; t++)
        if (strlen(names[t]) <= k) return 0;
    return k;
}

static size_t shared_start(const char names[ARK_TRIBES + 1][ARK_NAME_MAX]) {
    size_t k = 0, c;
    for (; (c = utf8_char(names[1] + k)); k += c)
        for (int t = 2; t <= ARK_TRIBES; t++)
            if (strncmp(names[t] + k, names[1] + k, c)) return k;
    return 0;  /* all the same: nothing would be left */
}

int arks_read(const void *config, const void *yokai, const void *used, const ArkNames *names) {
    static Tag tags[ARKS_MAX];
    ArkList *l = &lists[!shown];  /* only this function changes shown */
    l->count = l->nlines = 0;
    for (int t = 1; t <= ARK_TRIBES; t++) {
        char s[ARK_GIVES_MAX] = "";
        List own = table_items(config, KIND_TRIBE, tribe_table((uint32_t)t));
        for (int i = 0; i < own.n && !*s; i++) item_name(names, get32(own.p + i * ITEM_SIZE), s);
        clip(l->tribe[t], sizeof l->tribe[t], s);
        arks_fold(l->tribe_fold[t], sizeof l->tribe_fold[t], l->tribe[t]);
    }
    l->tribe_end = shared_end(l->tribe), l->tribe_start = l->tribe_end ? 0 : shared_start(l->tribe);

    /* In the order of their numbers, so a line's first Ark is its lowest. A number two rows have is one tag still. */
    List rows = list_at(config, LIST_A, ARKS_MAX);
    int n = 0, nused = 0;
    for (int i = 0; i < rows.n; i++) {
        uint32_t number = get32(rows.p + i * ROW_SIZE + ROW_FIRST), last = get32(rows.p + i * ROW_SIZE + ROW_LAST);
        for (; n < ARKS_MAX; number++) {
            tags[n++] = (Tag){number, i};
            if (number >= last) break;
        }
    }
    qsort(tags, (size_t)n, sizeof *tags, by_number);
    for (int i = 0; i < n; i++) {
        if (i && tags[i].number == tags[i - 1].number) continue;
        Line *r = line_of(l, config, yokai, names, rows.p + tags[i].row * ROW_SIZE);
        Ark *ark = &r->line.ark;
        int u = is_used(used, tags[i].number, ark->daily);
        if (!r->line.count) r->first = r->line.first = tags[i].number;
        if (!r->line.count || (ark->used && !u)) ark->number = tags[i].number, ark->used = (uint8_t)u;
        r->line.count++, r->line.left += !u;
        l->count++, nused += u;
    }

    static int (*const by[ARK_SORTS])(const void *, const void *) = {by_name, by_tribe, by_rank};
    for (int s = 0; s < ARK_SORTS; s++) {
        for (int i = 0; i < l->nlines; i++) l->order[s][i] = &l->lines[i];
        qsort(l->order[s], (size_t)l->nlines, sizeof *l->order[s], by[s]);
    }
    int count = l->count, nlines = l->nlines;
    host_lock(&lock);
    shown = !shown;
    host_unlock(&lock);
    __atomic_add_fetch(&changes, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "yw4: arks: %d read, %d lines, %d used\n", count, nlines, nused);
    return count;
}

/* ---- The page */
static int unlimited[2];  /* under lock: the ones that work once, the daily ones */
void arks_unlimited(int once, int daily) {
    host_lock(&lock);
    int other = unlimited[0] != once || unlimited[1] != daily;
    unlimited[0] = once, unlimited[1] = daily;
    host_unlock(&lock);
    if (other) __atomic_add_fetch(&changes, 1, __ATOMIC_RELEASE);
}

int arks_count(void) {
    host_lock(&lock);
    int n = lists[shown].count;
    host_unlock(&lock);
    return n;
}

void arks_tribe_name(int tribe, char *out) {
    if (tribe < 0 || tribe > ARK_TRIBES) tribe = 0;
    char name[ARK_NAME_MAX];
    host_lock(&lock);
    memcpy(name, lists[shown].tribe[tribe], sizeof name);
    size_t n = strlen(name), end = lists[shown].tribe_end, start = lists[shown].tribe_start;
    host_unlock(&lock);
    if (n > end) n -= end;
    while (n && name[n - 1] == ' ') n--;
    name[n] = 0;
    clip(out, ARK_TRIBE_MAX, name + (n > start ? start : 0));
}

/* How many bytes of space are at p: also the wide one (U+3000) a Japanese keyboard types */
static size_t space_at(const char *p) {
    return *p && (unsigned char)*p <= ' ' ? 1 : !strncmp(p, "\xe3\x80\x80", 3) ? 3 : 0;
}

/* The search's words, folded: a zero after each, and an empty one at the end */
static void split(char words[SEARCH_MAX + 1], const char *search) {
    arks_fold(words, SEARCH_MAX, search ? search : "");
    char *o = words;
    for (const char *p = words; *p;) {  /* in place: what is written is never longer than what was read */
        size_t space = space_at(p);
        if (!space) {
            *o++ = *p++;
            continue;
        }
        p += space;
        if (o > words && o[-1]) *o++ = 0;
    }
    if (o > words && o[-1]) *o++ = 0;
    *o = 0;
}

static int has_words(const ArkList *l, const Line *r, const char *words) {
    for (const char *w = words; *w; w += strlen(w) + 1)
        if (!strstr(r->name, w) && !strstr(l->tribe_fold[r->line.ark.tribe], w) && !strstr(r->always, w) &&
            !strstr(r->gives, w) && !strstr(r->first_time, w))
            return 0;
    return 1;
}

int arks_lines(const ArkQuery *q, int first, ArkLine *out, int max) {
    static const ArkQuery all = {0};
    if (!q) q = &all;
    if (first < 0) first = 0;
    char words[SEARCH_MAX + 1];
    split(words, q->search);
    int sort = q->sort > 0 && q->sort < ARK_SORTS ? q->sort : ARK_SORT_NAME, n = 0;
    host_lock(&lock);
    const ArkList *l = &lists[shown];
    for (int i = 0; i < l->nlines; i++) {
        const Line *r = l->order[sort][i];
        const Ark *a = &r->line.ark;
        if ((q->tribe && a->tribe != q->tribe) || (q->rank && a->rank != q->rank)) continue;
        if ((q->limit == ARK_LIMIT_ONCE && a->daily) || (q->limit == ARK_LIMIT_DAILY && !a->daily)) continue;
        int free = unlimited[!!a->daily];
        if ((q->hide_used && !r->line.left && !free) || !has_words(l, r, words)) continue;
        if (out && n >= first && n - first < max) {
            out[n - first] = r->line;
            if (free) out[n - first].left = r->line.count, out[n - first].ark.used = 0;
        }
        n++;
    }
    host_unlock(&lock);
    return n;
}
