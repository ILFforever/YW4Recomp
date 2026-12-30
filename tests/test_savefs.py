"""runtime/src/savefs.c, driven as the game's requests drive it: a save that can't reach the disk must tell the game so and
leave the last whole save in place."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"

DRIVER = r"""
#include "savefs.c"
#ifdef _WIN32
#include <windows.h>
#undef GPTR
#define GPTR(v) ((void *)(uintptr_t)(v))
#endif

/* What savefs.c needs of the rest */
static char said[2000];
void yw4_show_message(const char *text) { snprintf(said, sizeof said, "%s", text); }
uint64_t yw4_image_base;
int yw4_replay_done;
GuestFn yw4_lookup(uint64_t addr) { (void)addr; return NULL; }
int scene_on_title(void) { return 0; }
uint64_t hid_current_buttons(void) { return 0; }
int window_key_x_held(void) { return 0; }
int window_repaint(int keep) { (void)keep; return -1; }
int gamemenu_choice_take(void) { return -1; }
void gamemenu_live_popup(void) {}
void gamemenu_diary_begin(const char *title, const GameMenuDiaryRow *rows, int n, int sel, const char *back) {
    (void)title, (void)rows, (void)n, (void)sel, (void)back;
}
void gamemenu_diary_confirm(const char *title, const char *body, const char *no, const char *yes) {
    (void)title, (void)body, (void)no, (void)yes;
}
void gamemenu_diary_end(void) {}
Service *ipc_service_new(const char *name, ServiceHandler h, void *state) {
    Service *s = calloc(1, sizeof *s);
    s->name = name, s->handler = h, s->state = state;
    return s;
}
void ipc_return_object(IpcResponse *resp, Service *s) { resp->objects[resp->nobjects++] = s; }
void ipc_unimplemented(Service *s, IpcRequest *req, IpcResponse *resp) { (void)s, (void)req, (void)resp; abort(); }

static Service *fs;
static IpcResponse resp;
static uint32_t call(Service *s, uint32_t cmd, const char *path, uint64_t a, uint64_t b, uint64_t c, const void *in) {
    uint64_t data[3] = {a, b, c};
    IpcRequest req = {.cmd = cmd, .data = (const uint8_t *)data, .data_size = sizeof data};
    if (path) req.x[req.nx++] = (IpcBuffer){(uint64_t)(uintptr_t)path, strlen(path) + 1};
    if (in) req.a[req.na++] = (IpcBuffer){(uint64_t)(uintptr_t)in, c};
    memset(&resp, 0, sizeof resp);
    s->handler(s, &req, &resp);
    return resp.result;
}
/* The whole save as the game does it: open, write, close, Commit. The Commit's result. */
static uint32_t save(const char *text) {
    if (call(fs, 8, "/head.yw", 2, 0, 0, NULL)) return 1;
    Service *f = resp.objects[0];
    call(f, 0 + 1, NULL, 0, 0, strlen(text), text);
    f->close(f->state);
    return call(fs, 10, NULL, 0, 0, 0, NULL);
}

int main(int argc, char **argv) {
    (void)argc;
    static const uint8_t uid[16] = {1};
    if (savefs_init(argv[1])) return 2;
    savefs_open(0x100, uid, 1, NULL);
    if (savefs_open(0x100, uid, 0, &fs)) return 3;
    printf("make %u\n", call(fs, 0, "/head.yw", 0, 5, 0, NULL));
    printf("first %#x\n", save("first"));
#ifdef _WIN32
    /* Its bytes locked by "another program", every write fails, and only once the buffer is flushed: like a full disk */
    char p[1024];
    snprintf(p, sizeof p, "%s/head.yw", ((SaveFs *)fs->state)->root);
    HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (call(fs, 8, "/head.yw", 2, 0, 0, NULL)) return 4;
    Service *f = resp.objects[0];
    printf("write %#x\n", call(f, 1, NULL, 0, 0, 5, "SECON"));
    LockFile(h, 0, 0, 1 << 20, 0);
    f->close(f->state);
    CloseHandle(h);
    uint32_t r = call(fs, 10, NULL, 0, 0, 0, NULL);
    printf("commit %#x told %d\n", r, !!strstr(said, "couldn't save"));
    FILE *now = fopen(p, "rb");
    char text[16] = "";
    if (now) text[fread(text, 1, 15, now)] = 0, fclose(now);
    printf("now %s\n", text);
#endif
    printf("third %#x\n", save("third"));
    return 0;
}
"""


class SaveFsTest(unittest.TestCase):
    def test_failed_save_keeps_the_last_one(self):
        with tempfile.TemporaryDirectory() as tmp:
            t, rt = Path(tmp), RUNTIME / "src"
            (t / "drv.c").write_text(DRIVER)
            exe = t / "savefs.exe"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", "-Werror", "-Wno-unused-function", "-Wno-macro-redefined",
                            *([] if sys.platform == "win32" else ["-D_GNU_SOURCE"]), f"-I{RUNTIME / 'include'}", f"-I{rt}",
                            f"-I{check.REPO / 'third_party' / 'vulkan' / 'include'}",
                            "-o", str(exe), str(t / "drv.c"), str(rt / "savejournal.c"), str(rt / "host.c"), "-pthread",
                            *(["-lwinmm"] if sys.platform == "win32" else [])], check=True)
            (t / "save").mkdir()
            got = subprocess.run([str(exe), str(t / "save")], capture_output=True, text=True, timeout=60)
            self.assertEqual(got.returncode, 0, got.stderr)
            lines = ["make 0", "first 0"]
            if sys.platform == "win32":  # 0x3c02: not enough space
                lines += ["write 0", "commit 0x3c02 told 1", "now first"]
            self.assertEqual(got.stdout.splitlines(), lines + ["third 0"], got.stderr)
            files = [p for p in (t / "save").rglob("*") if p.is_file()]
            self.assertEqual([p.name for p in files], ["head.yw"])  # no backup left behind
            self.assertEqual(files[0].read_bytes(), b"third")


if __name__ == "__main__":
    unittest.main()
