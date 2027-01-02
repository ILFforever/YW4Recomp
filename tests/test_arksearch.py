"""runtime/src/arksearch.c and arkfavs.c: the Ark Book's search, and the favourites' file."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"

DRIVER = r"""
#include <stdio.h>
#include <string.h>
#include "arkfavs.h"
#include "arksearch.h"

/* what arks.c and settings.c give */
void arks_fold(char *out, size_t size, const char *s) {
    size_t n = 0;
    for (; *s && n + 1 < size; s++) out[n++] = (char)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s);
    out[n] = 0;
}
void arks_tribe_name(int t, char *out) { strcpy(out, t == 1 ? "Goriki" : t == 6 ? "Omamori" : ""); }
const char *settings_file_name(void) { return ""; }

static int bad;
static ArkEntry e[8];
static int n;
static void add(const char *name, int kind, int tribe, int rank, int left, int fav, const char *prize, float chance) {
    ArkEntry *x = &e[n++];
    snprintf(x->line.ark.name, sizeof x->line.ark.name, "%s", name);
    x->line.ark.kind = (uint8_t)kind, x->line.ark.tribe = (uint8_t)tribe, x->line.ark.rank = (uint8_t)rank;
    x->line.left = left, x->line.count = 1, x->fav = (uint8_t)fav, x->tier = kind == ARK_ITEMS;
    x->line.ark.nprizes = 1, x->line.ark.prize[0].chance = chance;
    snprintf(x->line.ark.prize[0].name, sizeof x->line.ark.prize[0].name, "%s", prize);
}
static const char *label(const ArkEntry *x) { return x->tier ? "High tier" : ""; }
static void want(int line, ArkFind f, const char *names, int prizes) {
    ArkFound r;
    char got[400] = "";
    arkfind_run(&f, e, n, label, &r);
    for (int i = 0; i < r.n; i++) strcat(got, i ? "," : ""), strcat(got, e[r.at[i]].line.ark.name);
    if (strcmp(got, names) || r.prizes != prizes) printf("line %d: got [%s] %d, want [%s] %d\n", line, got, r.prizes, names, prizes), bad = 1;
}
#define WANT(names, prizes, ...) want(__LINE__, (ArkFind){__VA_ARGS__}, names, prizes)

int main(void) {
    add("Nekomata", ARK_YOKAI, 1, 3, 1, 0, "Milk", 0.1f);
    add("Komasan", ARK_YOKAI, 6, 4, 0, 1, "Five-Star Coin", 0.05f);
    add("Amaterasu's Staff", ARK_PRIZE, 0, 0, 1, 0, "Five-Star Coin", 0.5f);
    add("Star and Milk", ARK_ITEMS, 0, 0, 1, 0, "Crank-a-Coin", 1);
    add("\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93", ARK_YOKAI, 6, 6, 1, 0, "", 0);  /* Komasan */
    WANT("", 0, .text = "  ");
    WANT("Komasan", 0, .text = "koma");                                    /* not inside Nekomata */
    WANT("Amaterasu's Staff,Komasan", 2, .text = "five star coin");        /* no hyphen; the likelier first */
    WANT("Amaterasu's Staff", 0, .text = "AMATERASUS");
    WANT("Star and Milk,Nekomata", 1, .text = "milk");                     /* a name before a prize */
    WANT("Star and Milk", 0, .text = "high");                              /* what it is called in the book */
    WANT("Komasan,\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93", 0, .text = "omamori ");  /* a tribe */
    WANT("\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93", 0, .text = "\xe3\x81\x95\xe3\x82\x93");  /* Japanese: anywhere in it */
    WANT("Komasan", 0, .favs = 1);
    WANT("Nekomata", 0, .kind = ARKKIND_YOKAI, .rank = 3);
    WANT("\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93", 0, .tribe = 6, .unused = 1);
    WANT("\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93,Komasan,Nekomata", 0, .kind = ARKKIND_YOKAI, .by = ARKBY_RANK);
    WANT("Komasan,Nekomata,\xe3\x82\xb3\xe3\x83\x9e\xe3\x81\x95\xe3\x82\x93", 0, .kind = ARKKIND_YOKAI, .by = ARKBY_NAME);
    WANT("", 0, .text = "zzz");
    /* the favourites: read from the file, and written whole */
    if (!arkfavs_has(7) || arkfavs_has(8)) puts("not read"), bad = 1;
    if (!arkfavs_toggle(8, "Komasan") || arkfavs_toggle(7, "") || !arkfavs_has(8) || arkfavs_has(7)) puts("not changed"), bad = 1;
    puts(bad ? "fail" : "ok");
    return bad;
}
"""


class ArkSearchTest(unittest.TestCase):
    def test_finds_and_keeps(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(DRIVER, encoding="utf-8")
            (t / "favs.txt").write_text("7 Old one\nnot a line\n9 Another\n")
            exe, rt = t / "drv.exe", RUNTIME / "src"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", "-Werror",
                            *([] if sys.platform == "win32" else ["-D_GNU_SOURCE"]), f"-I{RUNTIME / 'include'}", f"-I{rt}",
                            "-o", str(exe), str(t / "drv.c"), str(rt / "arksearch.c"), str(rt / "arkfavs.c"), str(rt / "host.c"),
                            "-pthread", "-lm", *(["-lwinmm"] if sys.platform == "win32" else [])], check=True)
            import os
            got = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8", timeout=60,
                                 env={**os.environ, "YW4_ARK_FAVOURITES": str(t / "favs.txt")})
            self.assertEqual(got.stdout.strip().splitlines()[-1:], ["ok"], got.stdout + got.stderr)
            self.assertEqual((t / "favs.txt").read_text().splitlines(), ["9 Another", "8 Komasan"])


if __name__ == "__main__":
    unittest.main()
