"""The virtual Ark (runtime/src/nfc.c) against a made-up Ark Scan page: what the game's reader thread asks for, the Ark the
overlay sends, the number it leaves in the page, and the list read on the game's thread. No game data in here."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"

DRIVER = r"""
#include "nfc.c"
#include <stdlib.h>

/* ---- What nfc.c needs of the rest */
static int cheat;  /* 0 off, 1 the daily Arks, 2 all */
int cheat_arks_unlimited(int daily) { return cheat >= (daily ? 1 : 2); }
static uint8_t image[READER_PTR + 8];  /* never written but at the two pointers */
uint64_t yw4_image_base;
static int signals, clears, calls;
static KEvent events[8];
static int nevents;
void yw4_kernel_lock(void) {}
void yw4_kernel_unlock(void) {}
KEvent *yw4_event_new(uint32_t *handle) { *handle = 100 + (uint32_t)nevents; return &events[nevents++]; }
void yw4_event_signal_from_host(KEvent *e) { signals += e == activate; }
void yw4_event_clear(KEvent *e) { (void)e, clears++; }

static uint8_t config[0xb0], yokai[0x70], items[8], used[0x1f48 + 300 * 8], row[0x48], record[0x38], battle[0x14],
    item[0x10], kind[0x18], prizes[0x18], prize[8];
static uint64_t loaded_vt[4], unloaded_vt[4], yokai_entry[1], item_entry[1];
enum { LOADED = 0x1000, UNLOADED = 0x2000 };
static uint64_t stack_top;  /* the hook's: a function it calls must have a frame below */
static void mess(CPUState *c) {  /* a game function keeps nothing of the caller's here: the hook must put it all back */
    calls++;
    if (stack_top && (c->sp >= stack_top || c->sp & 15)) puts("no frame of its own"), exit(1);
    for (int i = 0; i < 31; i++) c->x[i] = 0xdead;
    memset(c->v, 0xad, sizeof c->v);
}
static uint32_t attached[16];  /* the handles the game's events got */
static int nattached;
static void attach_fn(CPUState *c) {  /* (event, handle, owned, auto clear) */
    if (c->x[2] || c->x[3] != 1 || clears != nattached + 1) puts("attached wrong"), exit(1);
    attached[nattached++] = (uint32_t)c->x[1];
}
static void is_loaded(CPUState *c) { mess(c), c->x[0] = 1; }
static void not_loaded(CPUState *c) { mess(c), c->x[0] = 0; }
static void yokai_fn(CPUState *c) { uint64_t id = c->x[0]; mess(c), c->x[0] = id == 7 ? (uintptr_t)yokai_entry : 0; }
static void no_item(CPUState *c) { mess(c), c->x[0] = 0; }
static void item_fn(CPUState *c) {
    int ok = c->x[0] == (uintptr_t)items && c->x[1] == 9;
    mess(c), c->x[0] = ok ? (uintptr_t)item : 0;
}
GuestFn yw4_lookup(uint64_t addr) {
    if (addr == LOADED) return is_loaded;
    if (addr == UNLOADED) return not_loaded;
    if (addr == yw4_image_base + FN_YOKAI_NAME) return yokai_fn;
    return addr == yw4_image_base + fn_item[2] ? item_fn : no_item;
}
GuestFn yw4_resolve(uint64_t a) { (void)a; return attach_fn; }
uint64_t yw4_guest_symbol(const char *n) { (void)n; return 1; }

static int bad;
#define CHECK(x) ((x) ? (void)0 : (void)(printf("%d: %s\n", __LINE__, #x), bad++))
#define P(x) ((uint64_t)(uintptr_t)(x))

static uint32_t call(void (*fn)(CPUState *), CPUState *c) { fn(c); return (uint32_t)c->x[0]; }
#define CALL(fn, ...) call(fn, &(CPUState){.x = {__VA_ARGS__}})

static uint64_t reader[0x200 / 8];
static void step(uint32_t s) { *(uint32_t *)((uint8_t *)reader + READER_STEP) = s; }
static uint8_t page[0x400], page_was[0x400];
static int data(void) {  /* the page's state 5; 0: nothing in it changed */
    memset(page, 0x55, sizeof page), memset(page_was, 0x55, sizeof page_was);
    int r = yw4_hook_ark_data(&(CPUState){.x = {P(page)}});
    CHECK(r || !memcmp(page, page_was, sizeof page));
    return r;
}

static void open_page(void) {
    uint8_t ev[0x40];
    CHECK(CALL(yw4_nfc_Initialize, 0) == 0);
    CHECK(CALL(yw4_nfc_AttachAvailabilityChangeEvent, P(ev)) == 0);
    uint64_t handles[4] = {0};
    int32_t n = -1;
    CHECK(CALL(yw4_nfc_ListDevices, P(handles), P(&n), 4) == 0 && n == 1 && handles[0] && !handles[1]);
    CHECK(CALL(yw4_nfc_AttachActivateEvent, P(ev), P(handles)) == 0);
    CHECK(CALL(yw4_nfc_AttachDeactivateEvent, P(ev), P(handles)) == 0);
}

static void test_reader(void) {
    uint8_t info[0x60], out[32], same[32];
    uint64_t got = 99;
    memset(same, 0xa5, sizeof same);
    CHECK(!nfc_ark_waiting() && !nfc_ark_send(5) && !nfc_ark_scan_visit());
    open_page();
    uint32_t visit_was = nfc_ark_scan_visit();
    CHECK(!nfc_ark_waiting() && !nfc_ark_send(5) && !signals);
    uint32_t was = nfc_changes();
    step(2);
    CHECK(CALL(yw4_nfc_StartDetection, 0) == 0 && nfc_ark_waiting() && nfc_changes() != was);
    /* nothing on the reader yet */
    CHECK(CALL(yw4_nfc_GetTagInfo, P(info)) == R_NFC_NO_DEVICE);
    CHECK(CALL(yw4_nfc_SendCommandByPassThrough, P(out), P(&got)) == R_NFC_NO_DEVICE);
    step(8);
    CHECK(!data());
    /* numbers no tag can say */
    CHECK(!nfc_ark_send(0) && !nfc_ark_send(36 * 36 * 36) && nfc_ark_waiting() && !signals);

    was = nfc_changes();
    CHECK(nfc_ark_send(1 * 36 * 36 + 10 * 36 + 35) == 1 && signals == 1);
    CHECK(!nfc_ark_waiting() && nfc_changes() != was && !nfc_ark_send(6) && signals == 1);
    uint8_t uid[8];
    ark_uid(1 * 36 * 36 + 10 * 36 + 35, uid);
    memset(info, 0xa5, sizeof info);
    CHECK(CALL(yw4_nfc_GetTagInfo, P(info)) == 0);
    CHECK(!memcmp(info, uid, 7) && info[0xa] == 7 && info[0x20] == 1 && info[0x24] == 2);
    CHECK(info[0x57] == 0 && info[0x58] == 0xa5);  /* as long as a TagInfo */
    /* a command gives nothing and leaves the game's own bytes */
    memset(out, 0xa5, sizeof out);
    CHECK(CALL(yw4_nfc_SendCommandByPassThrough, P(out), P(&got)) == 0 && got == 0 && !memcmp(out, same, sizeof out));

    step(7);
    CHECK(!data());
    step(8);
    CHECK(data() == 1 && !memcmp(page + PAGE_DATA + 4, "1AZ", 3) && page[PAGE_STATE] == 6);
    CHECK(!page[PAGE_DATA + 0x10] && page[PAGE_DATA_OK] == 1 && page[PAGE_DATA_OK + 1] == 1 && page[PAGE_DATA_OK + 2] == 1);
    CHECK(page[PAGE_DATA - 1] == 0x55 && page[PAGE_DATA_OK + 3] == 0x55 && page[PAGE_STATE + 1] == 0x55);

    CHECK(CALL(yw4_nfc_StopDetection, 0) == 0 && !data());  /* taken off */
    CHECK(CALL(yw4_nfc_StartDetection, 0) == 0 && nfc_ark_waiting());
    CHECK(visit_was && nfc_ark_scan_visit() == visit_was);  /* the same one, however many Arks */
    CHECK(CALL(yw4_nfc_Finalize, 0) == 0 && !nfc_ark_waiting() && !nfc_ark_send(5) && !nfc_ark_scan_visit());
    open_page(), open_page();
    CHECK(nfc_ark_scan_visit() && nfc_ark_scan_visit() != visit_was);
    CHECK(nevents == 3);  /* the same three, every visit */
    CHECK(nattached == 9 && events[0].host_signalled && events[1].host_signalled && events[2].host_signalled);
    for (int i = 0; i < 9; i++) CHECK(attached[i] == 100 + (uint32_t)(i % 3));
}

static void test_used(void) {  /* the ID the game looks for in the save's list, and what it writes there */
    for (cheat = 0; cheat < 3; cheat++)
        for (int daily = 0; daily < 2; daily++) {
            static uint64_t page_[0x400 / 8];
            uint8_t row[0x48] = {0}, *page = (uint8_t *)page_, id[8] = {'Y', 'W', '4', 0, 0, 1, 2, 0}, none[8] = {0}, other[8];
            memset(other, 0xff, 8), memcpy(page + 0x3d7, id, 8), row[0x44] = (uint8_t)daily;
            CPUState c = {0};
            c.x[8] = (uintptr_t)row, c.x[19] = (uintptr_t)page, c.x[20] = (uintptr_t)(page + 0x3d7);
            int free = cheat >= (daily ? 1 : 2);
            CHECK(!yw4_hook_ark_used(&c) && c.x[8] == (uintptr_t)row && c.x[19] == (uintptr_t)page);
            CHECK(!memcmp(page + 0x3d7, free ? other : id, 8) && !memcmp((const void *)(uintptr_t)c.x[20], free ? none : id, 8));
            c.x[8] = 0;
            CHECK(!yw4_hook_ark_used(&c));  /* no such Ark */
        }
    cheat = 0;
}

static void put_list(uint8_t *at, const void *p, int n) {
    uint64_t v = P(p);
    memcpy(at, &v, 8), memcpy(at + 8, &n, 4);
}
static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, 4); }

static void test_waits(void) {  /* only the one register each call reads */
    CPUState c, was;
    for (int i = 0; i < 31; i++) c.x[i] = 1000 + (uint64_t)i;
    was = c;
    yw4_hook_ark_reader_wait(&c);
    CHECK(c.x[1] == 10000000), c.x[1] = was.x[1], CHECK(!memcmp(c.x, was.x, sizeof c.x));
    yw4_hook_ark_close_wait(&c);
    CHECK(c.x[0] == 1000000), c.x[0] = was.x[0], CHECK(!memcmp(c.x, was.x, sizeof c.x));
}

static void test_list(void) {
    static uint64_t game[0x5800 / 8];
    *(uint64_t *)(image + GAME_PTR) = P(game);
    loaded_vt[3] = LOADED, unloaded_vt[3] = UNLOADED;
    uint64_t vt = P(loaded_vt);
    memcpy(config, &vt, 8), memcpy(yokai, &vt, 8), memcpy(items, &vt, 8);
    game[G_ARKS / 8] = P(config), game[G_YOKAI / 8] = P(yokai), game[G_ITEMS / 8] = P(items), game[G_USED / 8] = P(used);
    yokai_entry[0] = P("Alpha"), item_entry[0] = P("Medal");
    uint64_t e = P(item_entry);
    memcpy(item + 8, &e, 8);
    put32(row, 500), put32(row + 4, 500), put32(row + 8, 50), put32(row + 0xc, 7);
    put32(kind, 1), put32(prizes, 50), put32(prize, 9), prize[6] = 1;
    put_list(config + 0x60, kind, 1), put_list(kind + 8, prizes, 1), put_list(prizes + 8, prize, 1);
    put32(record, 7), battle[4] = 2, battle[5] = 6;
    put_list(config + 0x40, row, 1), put_list(yokai + 0x40, record, 1), put_list(yokai + 0x60, battle, 1);

    CPUState c, was;
    memset(&c, 0, sizeof c), memset(c.v, 0x11, sizeof c.v);
    for (int i = 0; i < 31; i++) c.x[i] = 1000 + (uint64_t)i;
    c.sp = stack_top = 0x8000, was = c;
    step(1);
    CHECK(!yw4_hook_ark_wait(&c) && !calls && !arks_count());  /* the reader isn't ready */
    step(2);
    CHECK(!yw4_hook_ark_wait(&c) && calls && arks_count() == 1);
    CHECK(!memcmp(&c, &was, sizeof c));
    ArkLine l;
    CHECK(arks_lines(&(ArkQuery){0}, 0, &l, 1) == 1 && l.ark.number == 500 && l.ark.tribe == 2 && l.ark.rank == 6);
    CHECK(!strcmp(l.ark.name, "Alpha") && !strcmp(l.ark.always, "Medal"));
    vt = P(unloaded_vt), memcpy(config, &vt, 8);
    CHECK(!yw4_hook_ark_wait(&c) && !arks_count());  /* a table that isn't there: an empty list */
    *(uint64_t *)(image + GAME_PTR) = 0;
    CHECK(!yw4_hook_ark_wait(&c) && !arks_count());
}

int main(int argc, char **argv) {
    yw4_image_base = P(image);
    *(uint64_t *)(image + READER_PTR) = P(reader);
    if (argc == 2 && !strcmp(argv[1], "reader")) test_reader();
    else if (argc == 2 && !strcmp(argv[1], "list")) test_list();
    else if (argc == 2 && !strcmp(argv[1], "waits")) test_waits();
    else if (argc == 2 && !strcmp(argv[1], "used")) test_used();
    else bad++;
    puts(bad ? "fail" : "ok");
    return bad != 0;
}
"""


class NfcTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        t, rt = Path(tmp.name), RUNTIME / "src"
        (t / "drv.c").write_text(DRIVER, encoding="utf-8")
        cls.exe = t / "nfc.exe"
        subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", "-Werror", "-Wno-macro-redefined",
                        *([] if sys.platform == "win32" else ["-D_GNU_SOURCE"]), f"-I{RUNTIME / 'include'}", f"-I{rt}", "-o",
                        str(cls.exe), str(t / "drv.c"), str(rt / "arks.c"), str(rt / "host.c"), "-pthread",
                        *(["-lwinmm"] if sys.platform == "win32" else [])], check=True)

    def run_driver(self, name: str) -> None:
        got = subprocess.run([str(self.exe), name], capture_output=True, text=True, timeout=60)
        self.assertEqual(got.stdout.strip().splitlines()[-1:], ["ok"], got.stdout + got.stderr[-2000:])

    def test_reader(self):
        self.run_driver("reader")

    def test_waits(self):
        self.run_driver("waits")

    def test_unlimited_arks_leave_the_save_alone(self):
        self.run_driver("used")

    def test_list_is_read_from_the_games_tables(self):
        self.run_driver("list")


if __name__ == "__main__":
    unittest.main()
