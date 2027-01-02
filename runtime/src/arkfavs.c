/* The favourite Arks (arkfavs.h): a line each, its number and its name. */
#include "arkfavs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "settings.h"

enum { MOST = 256 };
static HostLock lock = HOST_LOCK_INIT;
static struct {
    uint32_t ark;
    char name[64];
} favs[MOST];
static int nfavs, loaded;

/* "" : not kept */
static void file_name(char *out, size_t n) {
    const char *e = getenv("YW4_ARK_FAVOURITES"), *s = settings_file_name();
    if (e && *e) {
        snprintf(out, n, "%s", e);
        return;
    }
    const char *a = strrchr(s, '/'), *b = strrchr(s, '\\'), *end = b > a || !a ? b : a;
    if (!*s) out[0] = 0;
    else snprintf(out, n, "%.*sark_favourites.txt", end ? (int)(end - s + 1) : 0, s);
}

static void load(void) {  /* under lock */
    if (loaded) return;
    loaded = 1;
    char path[1024], line[160];
    file_name(path, sizeof path);
    FILE *f = path[0] ? fopen(path, "r") : NULL;
    if (!f) return;
    while (nfavs < MOST && fgets(line, sizeof line, f)) {
        char *rest;
        unsigned long v = strtoul(line, &rest, 10);
        if (rest == line || !v || v > UINT32_MAX) continue;
        line[strcspn(line, "\r\n")] = 0;
        favs[nfavs].ark = (uint32_t)v;
        snprintf(favs[nfavs++].name, sizeof favs->name, "%s", rest + strspn(rest, " "));
    }
    fclose(f);
}

static void save(void) {  /* under lock; into a new file first, so the old one is never half written */
    char path[1024], tmp[1032];
    file_name(path, sizeof path);
    if (!path[0]) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    int bad = !f;
    for (int i = 0; f && i < nfavs; i++) fprintf(f, "%u %s\n", favs[i].ark, favs[i].name);
    if (f) bad = ferror(f) || host_file_sync(f), bad |= fclose(f) != 0;
    if (bad || host_replace_file(tmp, path)) fprintf(stderr, "yw4: ark book: couldn't save %s\n", path), remove(tmp);
}

static int find(uint32_t ark) {
    for (int i = 0; i < nfavs; i++)
        if (favs[i].ark == ark) return i;
    return -1;
}

int arkfavs_has(uint32_t ark) {
    host_lock(&lock);
    load();
    int has = find(ark) >= 0;
    host_unlock(&lock);
    return has;
}

int arkfavs_toggle(uint32_t ark, const char *name) {
    host_lock(&lock);
    load();
    int i = find(ark), on = i < 0 && nfavs < MOST;
    if (on) {
        favs[nfavs].ark = ark;
        snprintf(favs[nfavs++].name, sizeof favs->name, "%s", name);
    } else if (i >= 0) {
        memmove(&favs[i], &favs[i + 1], (size_t)(nfavs - i - 1) * sizeof *favs), nfavs--;
    }
    save();
    host_unlock(&lock);
    return on;
}
