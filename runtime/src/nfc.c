/* nn::nfc, native: a reader of our own that the overlay holds a virtual Ark to (issue #52: there was none at all).
 *
 * The Yo-kai Pad's Ark Scan reads the Ark toys over NFC. Its reader thread (NfcThreadNX, CNfcTagAccessor's
 * main+0x959610, the only caller of nn::nfc) works through a list of steps the page (yw::CMenuNfc) gives it:
 *   Initialize, ListDevices, the events; StartDetection, then it waits for the "activate" event, as long as the page
 *   is open; GetTagInfo, the tag's ID; SendCommandByPassThrough, the tag's pages, the second time with the tag's
 *   password; StopDetection; Finalize when the page closes.
 * The page reads what the tag's data says (main+0x724850, its state 5): a number, three base-36 digits, and a flag. From
 * there on only those count: f_724ae0 (state 7) looks the number up in the game's Ark table, checks the tag's ID
 * against the save's lists of used Arks (once, or once a day), and the rest of the page draws the prizes and saves.
 *
 * So the virtual Ark is the number itself. It is not a copy of a tag: no password, no key, nothing read from a toy or
 * kept here. The reader lists one device and signals "activate" when the overlay sends an Ark (nfc_ark_send); the
 * commands to the tag succeed and write nothing, which passes the password's check too (the expected answer waits in
 * the same bytes the tag's answer goes to); and state 5 is replaced by writing the number where the tag's would be
 * (yw4_hook_ark_data). The tag's ID is made from the number (ark_uid), so the game's own limits hold.
 * A real reader (README, "a USB NFC reader for real ones") would pass the same commands on to the toy instead.
 *
 * The Arks to choose from are the game's own table, copied from its memory when the page is about to wait
 * (yw4_hook_ark_wait, on the game's thread; arks.h). */
#include <stdio.h>
#include <string.h>

#include "arks.h"
#include "cheats.h"
#include "hle.h"
#include "host.h"
#include "kernel.h"
#include "nfc.h"
#include "yw4load.h"

#define R_OK 0u
#define R_NFC_NO_DEVICE (127u | (64u << 9)) /* 0x807f: the game's "no device" */

static HostLock lock = HOST_LOCK_INIT;
static int waiting;       /* written under lock, read without */
static uint32_t held;     /* under lock: the Ark on the reader, 0 none */
static uint32_t changes;
static uint32_t visits, visit;  /* under lock; visit is read without */
static KEvent *activate;  /* made once, never freed */

int nfc_ark_waiting(void) { return __atomic_load_n(&waiting, __ATOMIC_ACQUIRE); }
uint32_t nfc_ark_scan_visit(void) { return __atomic_load_n(&visit, __ATOMIC_ACQUIRE); }
uint32_t nfc_changes(void) { return __atomic_load_n(&changes, __ATOMIC_ACQUIRE); }

/* under lock */
static void wait_set(int on) {
    if (waiting == on) return;
    __atomic_store_n(&waiting, on, __ATOMIC_RELEASE);
    __atomic_add_fetch(&changes, 1, __ATOMIC_ACQ_REL);
}

enum { NUMBER_MAX = 36 * 36 * 36 - 1 };  /* three digits */

int nfc_ark_send(uint32_t number) {
    if (!number || number > NUMBER_MAX) return 0;
    host_lock(&lock);
    int ok = waiting && activate;
    if (ok) held = number, wait_set(0);
    host_unlock(&lock);
    if (ok) yw4_event_signal_from_host(activate);
    fprintf(stderr, "yw4: nfc: virtual Ark %s\n", ok ? "on the reader" : "not taken: Ark Scan isn't waiting");
    return ok;
}

/* StartDetection: the reader waits from here; StopDetection, Finalize: no more */
static void detect(int on) {
    host_lock(&lock);
    held = 0;
    wait_set(on);
    host_unlock(&lock);
}

/* Initialize, Finalize: Ark Scan opens, closes */
static void visiting(int on) {
    detect(0);
    host_lock(&lock);
    if (on && !++visits) visits = 1;
    __atomic_store_n(&visit, on ? visits : 0, __ATOMIC_RELEASE);
    host_unlock(&lock);
}

static uint32_t held_now(void) {
    host_lock(&lock);
    uint32_t n = held;
    host_unlock(&lock);
    return n;
}

void yw4_nfc_Initialize(CPUState *c) {
    fprintf(stderr, "yw4: nfc: Ark Scan opened\n");
    visiting(1);
    c->x[0] = R_OK;
}

void yw4_nfc_Finalize(CPUState *c) {
    visiting(0);
    c->x[0] = R_OK;
}

/* The game clears, polls and destroys the events it attaches, so they are real ones. The handle isn't the
 * SystemEventType's to close, so one event serves every visit. */
static void attach(CPUState *c, KEvent **event, uint32_t *handle) {
    yw4_kernel_lock();
    if (!*event) {
        *event = yw4_event_new(handle);
        (*event)->host_signalled = 1;
    }
    yw4_event_clear(*event);
    yw4_kernel_unlock();
    uint64_t lr = c->x[30];
    c->x[1] = *handle, c->x[2] = 0, c->x[3] = 1; /* x0 is already the event; auto clear */
    yw4_resolve(yw4_guest_symbol("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"))(c);
    c->x[30] = lr;
    c->x[0] = R_OK;
}

/* AttachAvailabilityChangeEvent(os::SystemEventType *): readers coming and going; ours stays */
void yw4_nfc_AttachAvailabilityChangeEvent(CPUState *c) {
    static KEvent *event;
    static uint32_t handle;
    attach(c, &event, &handle);
}

/* AttachActivateEvent(os::SystemEventType *, DeviceHandle const &): a tag is on the reader */
void yw4_nfc_AttachActivateEvent(CPUState *c) {
    static uint32_t handle;
    attach(c, &activate, &handle);
}

/* AttachDeactivateEvent(os::SystemEventType *, DeviceHandle const &): the tag was taken away; the page only clears it */
void yw4_nfc_AttachDeactivateEvent(CPUState *c) {
    static KEvent *event;
    static uint32_t handle;
    attach(c, &event, &handle);
}

/* ListDevices(DeviceHandle *, int *count, int max): one reader. The handle is 8 bytes only we look at. */
void yw4_nfc_ListDevices(CPUState *c) {
    int32_t n = (int32_t)c->x[2] > 0;
    if (n) *(uint64_t *)GPTR(c->x[0]) = 1;
    *(int32_t *)GPTR(c->x[1]) = n;
    c->x[0] = R_OK;
}

/* GetNpadId(uint32_t *, DeviceHandle const &): the controller the reader is in; the game picks the one in use among
 * several. There is one: the handheld's. */
void yw4_nfc_GetNpadId(CPUState *c) {
    *(uint32_t *)GPTR(c->x[0]) = 0x20;
    c->x[0] = R_OK;
}

void yw4_nfc_StartDetection(CPUState *c) {
    detect(1);
    c->x[0] = R_OK;
}

void yw4_nfc_StopDetection(CPUState *c) {
    detect(0);
    c->x[0] = R_OK;
}

/* GetTagInfo(TagInfo *, DeviceHandle const &): the ID (up to 10 bytes, its length at +0xa), +0x20 the protocol (1: type
 * A), +0x24 the tag's type (2: NFC Forum type 2, the one the page takes) */
void yw4_nfc_GetTagInfo(CPUState *c) {
    uint32_t n = held_now();
    if (!n) {
        c->x[0] = R_NFC_NO_DEVICE;
        return;
    }
    uint8_t *t = GPTR(c->x[0]), uid[8];
    ark_uid(n, uid);
    memset(t, 0, 0x58);
    memcpy(t, uid, 7), t[0xa] = 7;
    t[0x20] = 1, t[0x24] = 2;
    c->x[0] = R_OK;
}

/* KeepPassThroughSession, ReleasePassThroughSession (DeviceHandle const &) */
void yw4_nfc_session(CPUState *c) { c->x[0] = R_OK; }

/* SendCommandByPassThrough(void *out, size_t *out_size, DeviceHandle const &, void const *command, size_t, size_t,
 * TimeSpan): there is no tag to answer. `out` is left as it is: for the password it holds the answer the game expects. */
void yw4_nfc_SendCommandByPassThrough(CPUState *c) {
    *(uint64_t *)GPTR(c->x[1]) = 0;
    c->x[0] = held_now() ? R_OK : R_NFC_NO_DEVICE;
}

/* ---- the page's side, on the game's thread */
enum {
    GAME_PTR = 0x1548fd8,    /* G: the game's globals */
    G_YOKAI = 0x88,          /* G + this: the table of Yo-kai */
    G_ITEMS = 0x140,         /* the tables of items */
    G_ARKS = 0x710,          /* the Ark table (yw::GDSNFCConfig) */
    G_USED = 0x57c8,         /* the save's lists of used Arks (yw::CGDDNfcStatus) */
    READER_PTR = 0x56b7f70,  /* the page's reader: +0x1a8 its step, 2 ready to wait, 8 the last step's data is there */
    READER_STEP = 0x1a8,
    PAGE_DATA = 0x3a4,       /* the tag's data, 0x30 bytes: +4 the number's three digits, +0x10 the flag */
    PAGE_DATA_OK = 0x3d4,    /* three bytes: the data's three checksums hold */
    PAGE_STATE = 0x3f1,
    FN_YOKAI_NAME = 0x4e2040, /* (Yo-kai) -> its name's entry, 0 none; the entry's first word is the string */
};
/* (the tables, item) -> its record, 0: not that kind of item; record + 8 is its name's entry */
static const uint32_t fn_item[] = {0x4dc5d0, 0x4dc890, 0x4dc9a0, 0x4dcab0};

static uint64_t at(uint64_t p, uint64_t off) { return p ? *(const uint64_t *)GPTR(p + off) : 0; }

/* Calls a game function with x0, x1 on a frame below the hook's stack; returns x0. c is put back. */
static uint64_t guest_call(CPUState *c, uint64_t addr, uint64_t a0, uint64_t a1) {
    GuestFn fn = yw4_lookup(addr);
    if (!fn) return 0;
    CPUState saved = *c;
    c->sp = (saved.sp - 0x100) & ~(uint64_t)15;
    c->x[0] = a0, c->x[1] = a1;
    fn(c);
    uint64_t r = c->x[0];
    *c = saved;
    return r;
}

/* A table of the game's, or 0 while it isn't loaded (its slot 3 says so, as the game asks before each use) */
static uint64_t table(CPUState *c, uint64_t off) {
    uint64_t t = at(*(const uint64_t *)GPTR(yw4_image_base + GAME_PTR), off), vt = at(t, 0);
    return vt && (guest_call(c, at(vt, 0x18), t, 0) & 1) ? t : 0;
}

/* Names asked for during one read: the same items come up in every prize list */
static struct Names {
    CPUState *c;
    uint64_t items;
    struct { uint32_t id; const char *name; } seen[256];
    int n;
} names;

static const char *yokai_name(void *ctx, uint32_t id) {
    struct Names *s = ctx;
    return GPTR(at(guest_call(s->c, yw4_image_base + FN_YOKAI_NAME, id, 0), 0));
}

static const char *item_name(void *ctx, uint32_t id) {
    struct Names *s = ctx;
    for (int i = 0; i < s->n; i++)
        if (s->seen[i].id == id) return s->seen[i].name;
    uint64_t r = 0;
    for (size_t i = 0; s->items && !r && i < sizeof fn_item / sizeof *fn_item; i++)
        r = guest_call(s->c, yw4_image_base + fn_item[i], s->items, id);
    const char *name = r ? GPTR(at(at(r, 8), 0)) : NULL;
    if (s->n < (int)(sizeof s->seen / sizeof *s->seen)) s->seen[s->n].id = id, s->seen[s->n++].name = name;
    return name;
}

static int step_is(uint32_t step) {
    uint64_t reader = *(const uint64_t *)GPTR(yw4_image_base + READER_PTR);
    return reader && *(const uint32_t *)GPTR(reader + READER_STEP) == step;
}

/* f_7243f0, the page's state 2, each update: once the reader is ready the page starts waiting, with the Ark table loaded
 * (its state 1 saw to that). The list for the overlay is read here, again for each Ark, so the used ones show. */
int yw4_hook_ark_wait(CPUState *c) {
    if (!step_is(2)) return 0;
    uint64_t arks = table(c, G_ARKS);
    names.c = c, names.items = table(c, G_ITEMS), names.n = 0;
    ArkNames fn = {&names, yokai_name, item_name};
    arks_unlimited(cheat_arks_unlimited(0), cheat_arks_unlimited(1));
    arks_read(GPTR(arks), GPTR(table(c, G_YOKAI)),
              GPTR(at(*(const uint64_t *)GPTR(yw4_image_base + GAME_PTR), G_USED)), &fn);
    return 0;
}

/* The reader thread (main+0x959610) asks for its "activate" event every 0.1 ms while Ark Scan is open: 2 to 3% of a core on
 * a PC (1 ms waits there). The event ends the wait at once, so only closing the page is noticed later, within a frame. */
int yw4_hook_ark_reader_wait(CPUState *c) {
    c->x[1] = 10 * 1000 * 1000;  /* ns */
    return 0;
}

/* f_8a22f0, the page closing: the main thread looks every 100 ms whether the reader thread has stopped, which stood the
 * picture still for that long. */
int yw4_hook_ark_close_wait(CPUState *c) {
    c->x[0] = 1000 * 1000;
    return 0;
}

/* f_724ae0, the page's state 7, once the Ark's row is found (x8; x19 the page): the tag's ID is next looked for in the save's
 * list of used Arks, and put in its first free place (x20 points to the ID). With the Unlimited Arks cheat the ID looked for
 * is one no list has, and what is put there is nothing: the place stays free and the save as it was. */
int yw4_hook_ark_used(CPUState *c) {
    static uint64_t nothing;
    enum { ROW_DAILY = 0x44, PAGE_ID = 0x3d7 };
    const uint8_t *row = GPTR(c->x[8]);
    if (!row || !cheat_arks_unlimited(row[ROW_DAILY] != 0)) return 0;
    memset((uint8_t *)GPTR(c->x[19]) + PAGE_ID, 0xff, 8);
    nothing = 0, c->x[20] = GADDR(&nothing);
    return 0;
}

/* f_724850, the page's state 5: with the tag's data read, decrypts it, checks it and goes on to state 6 (stop waiting).
 * With a virtual Ark there is nothing to decrypt: the number goes where the page looks for it. The flag stays 0; what
 * the toys use it for isn't known (one more draw from a prize list). */
int yw4_hook_ark_data(CPUState *c) {
    static const char digit[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    uint32_t n = held_now();
    if (!n || !step_is(8)) return 0;
    uint8_t *page = GPTR(c->x[0]);
    memset(page + PAGE_DATA, 0, 0x30);
    page[PAGE_DATA + 4] = (uint8_t)digit[n / 36 / 36];
    page[PAGE_DATA + 5] = (uint8_t)digit[n / 36 % 36];
    page[PAGE_DATA + 6] = (uint8_t)digit[n % 36];
    memset(page + PAGE_DATA_OK, 1, 3);
    page[PAGE_STATE] = 6;
    return 1;
}
