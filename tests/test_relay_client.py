"""Local play's connection to the relay (runtime/src/relay.c) and what it takes from it (ldn.c), against a small relay in here: one
that stops answering, one that goes away, one whose rooms have impossible numbers in them."""

from __future__ import annotations

import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"
HELLO, SCAN, NETINFO, PING = 1, 4, 6, 10

DRIVER = r"""
#include "relay.c"
#undef GPTR
#include "hle.h"
#include "kernel.h"
#include "yw4load.h"
#include <time.h>

/* What relay.c and ldn.c need of the rest */
void socket_note_gap(const char *what, int64_t *last) { (void)what, (void)last; }
void socket_relay_packet(uint32_t dst, uint16_t dport, uint32_t src, uint16_t sport, const uint8_t *data, size_t n) {
    (void)dst, (void)dport, (void)src, (void)sport, (void)data, (void)n;
}
void yw4_ldn_Initialize(CPUState *c);
void yw4_ldn_OpenStation(CPUState *c);
void yw4_ldn_Scan(CPUState *c);
void yw4_net_trace(const CPUState *c, const char *what) { (void)c, (void)what; }
int yw4_fake_internet(void) { return 0; }
void yw4_kernel_lock(void) {}
void yw4_kernel_unlock(void) {}
KEvent *yw4_event_new(uint32_t *h) { (void)h; return NULL; }
uint32_t yw4_handle_new(KObject *o) { (void)o; return 0; }
void yw4_event_signal_from_host(KEvent *e) { (void)e; }
GuestFn yw4_resolve(uint64_t a) { (void)a; return NULL; }
uint64_t yw4_guest_symbol(const char *n) { (void)n; return 0; }
static void report(const char *what, uint64_t pc, uint64_t addr) {
    (void)addr;
    printf("crash: %s at %#llx\n", what, (unsigned long long)pc), exit(3);
}

static uint8_t rooms[4 + 24 * 0x480];
static long scan_rooms(int ms) { uint64_t id = 1; return relay_request(RELAY_SCAN, &id, 8, rooms, sizeof rooms, ms); }
static int wait_udp(void) {
    for (int i = 0; i < 80 && !__atomic_load_n(&udp_ok, __ATOMIC_ACQUIRE); i++) host_sleep_ns(50000000);
    return __atomic_load_n(&udp_ok, __ATOMIC_ACQUIRE);
}

int main(int argc, char **argv) {
    (void)argc;
    const char *step = argv[1];
#ifdef _WIN32
    _putenv_s("YW4_RELAY", argv[2]);
#else
    setenv("YW4_RELAY", argv[2], 1);
#endif
    host_install_crash_handler(report);
    if (!strcmp(step, "slow")) {  /* no answer for a second: waits for it, without keeping a core busy */
        int64_t a = 0, b = 0;
        uint64_t rss;
        scan_rooms(200);
        host_process_usage(&a, &rss);
        long n = scan_rooms(1000);
        host_process_usage(&b, &rss);
        printf("%ld %s\n", n, b - a < 300000000 ? "idle" : "busy");
        return 0;
    }
    if (!strcmp(step, "change")) {  /* other settings: that connection ends, and nothing opened since is closed with it */
        scan_rooms(2000);
        printf("udp %d\n", wait_udp());
        relay_settings_changed();
        FILE *f[8];
        for (int i = 0; i < 8; i++) f[i] = tmpfile();
        host_sleep_ns(2500000000);
        int whole = 1;
        for (int i = 0; i < 8; i++) whole &= f[i] && fputs("x", f[i]) >= 0 && !fflush(f[i]);
        printf("files %d\n", whole);
        return 0;
    }
    if (!strcmp(step, "again")) {  /* the relay restarts */
        scan_rooms(2000);
        printf("udp %d\n", wait_udp());
        scan_rooms(300);  /* it hangs up on this */
        long n = scan_rooms(2000);
        printf("scan %ld udp %d\n", n, wait_udp());
        return 0;
    }
    if (!strcmp(step, "gone")) {  /* the relay hangs up while the game sends */
        scan_rooms(2000);
        static uint8_t some[1000];
        int bad = 0;
        for (int i = 0; i < 200 && !bad; i++) bad = relay_send_packet(1, 2, 3, 4, some, sizeof some), host_sleep_ns(10000000);
        printf("told %d\n", bad);
        return 0;
    }
    if (!strcmp(step, "stuck")) {  /* the relay is there but reads nothing more */
        scan_rooms(2000);
        static uint8_t some[1300];
        int64_t t0 = host_now_ns();
        while (!relay_send_packet(1, 2, 3, 4, some, sizeof some)) {}
        double s = (double)(host_now_ns() - t0) / 1e9;
        printf("%s\n", s < 25 ? "let go" : "hung");
        return 0;
    }
    if (!strcmp(step, "rooms")) {
        CPUState c = {0};
        static uint8_t out[2 * 0x480], filter[0x60];
        int32_t count = 0;
        yw4_ldn_Initialize(&c), yw4_ldn_OpenStation(&c);
        c.x[0] = GADDR(out), c.x[1] = GADDR(&count), c.x[2] = 2, c.x[3] = GADDR(filter);
        yw4_ldn_Scan(&c);
        uint16_t adv;
        memcpy(&adv, out + 0x50 + 0x21A, 2);
        printf("%d rooms, ssid %d, nodes %d of %d, name end %d, advertise data %#x\n", count, out[0x26], out[0x67], out[0x66],
               out[0x50 + 0x18 + 0xC + 0x20], adv);
        return 0;
    }
    return 1;
}
"""


class Relay:
    """Protocol 3's hello, UDP's BIND, and what the test wants for a scan"""

    def __init__(self, on_scan):
        while True:  # one number free for both (Windows keeps ranges of either for itself, Hyper-V's)
            self.tcp, self.udp = socket.socket(), socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.tcp.bind(("127.0.0.1", 0))
            try:
                self.udp.bind(self.tcp.getsockname())
                break
            except OSError:
                self.tcp.close(), self.udp.close()
        self.tcp.listen()
        self.on_scan, self.scans, self.ended = on_scan, 0, []
        threading.Thread(target=self.accept, daemon=True).start()
        threading.Thread(target=self.bind, daemon=True).start()

    def address(self) -> str:
        return "127.0.0.1:%d" % self.tcp.getsockname()[1]

    def close(self) -> None:
        self.tcp.close(), self.udp.close()

    def bind(self) -> None:
        try:
            while True:
                d, who = self.udp.recvfrom(2048)
                if d[8] == 1:
                    self.udp.sendto(b"\x01", who)
        except OSError:
            pass

    def accept(self) -> None:
        try:
            while True:
                threading.Thread(target=self.serve, args=(self.tcp.accept()[0],), daemon=True).start()
        except OSError:
            pass

    def serve(self, c: socket.socket) -> None:
        def send(kind: int, p: bytes) -> None:
            c.sendall(struct.pack("<IB", len(p) + 1, kind) + p)
        try:
            with c, c.makefile("rb") as f:
                while head := f.read(5):
                    n, kind = struct.unpack("<IB", head)
                    f.read(n - 1)
                    if kind == HELLO:
                        send(HELLO, struct.pack("<I", 3) + b"token123")
                    elif kind == PING:
                        send(PING, b"")
                    elif kind == SCAN:
                        self.scans += 1
                        if self.on_scan(self.scans, c, send):
                            return
        except OSError:
            pass
        finally:
            self.ended.append(time.monotonic())


class RelayTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        t, rt = Path(cls.tmp.name), RUNTIME / "src"
        (t / "drv.c").write_text(DRIVER)
        cls.exe = t / ("t.exe" if sys.platform == "win32" else "t")
        subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", "-Werror", "-Wno-macro-redefined",
                        *([] if sys.platform == "win32" else ["-D_GNU_SOURCE"]), f"-I{RUNTIME / 'include'}", f"-I{rt}", "-o",
                        str(cls.exe), str(t / "drv.c"), str(rt / "ldn.c"), str(rt / "host.c"), "-pthread",
                        *(["-lwinmm", "-lpsapi", "-lws2_32"] if sys.platform == "win32" else ["-lm"])], check=True)

    def run_step(self, step: str, on_scan) -> tuple[str, Relay]:
        relay = Relay(on_scan)
        self.addCleanup(relay.close)
        r = subprocess.run([str(self.exe), step, relay.address()], capture_output=True, text=True, timeout=90)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr[-2000:])
        return r.stdout.strip(), relay

    @staticmethod
    def none(_, c, send) -> None:
        send(SCAN, struct.pack("<I", 0))

    def test_waiting_is_idle(self):
        self.assertEqual(self.run_step("slow", lambda *_: None)[0], "-1 idle")

    def test_changed_settings(self):
        got, relay = self.run_step("change", self.none)
        now = time.monotonic()
        self.assertEqual(got.splitlines(), ["udp 1", "files 1"])
        self.assertEqual(len(relay.ended), 1)
        self.assertGreater(now - relay.ended[0], 1.5)  # at once, not only when the program ended

    def test_connects_again(self):
        def hang_up_once(n, c, send):
            if n == 2:
                return True
            self.none(n, c, send)
        self.assertEqual(self.run_step("again", hang_up_once)[0].splitlines(), ["udp 1", "scan 4 udp 1"])

    def test_relay_gone(self):
        def hang_up(n, c, send):
            self.none(n, c, send)
            c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("hh" if sys.platform == "win32" else "ii", 1, 0))
            return True
        self.assertEqual(self.run_step("gone", hang_up)[0], "told -1")

    def test_silent_relay_lets_the_game_go(self):
        def stuck(n, c, send):
            self.none(n, c, send)
            time.sleep(60)
        relay = Relay(stuck)
        self.addCleanup(relay.close)
        relay.udp.close()  # by TCP, where a full buffer waits
        r = subprocess.run([str(self.exe), "stuck", relay.address()], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.stdout.strip(), "let go", r.stderr[-2000:])

    def test_impossible_rooms(self):
        room = bytearray(b"\xff" * 0x480)
        got, _ = self.run_step("rooms", lambda n, c, send: send(SCAN, struct.pack("<I", 0xFFFFFFFF) + room))
        self.assertEqual(got, "1 rooms, ssid 32, nodes 8 of 8, name end 0, advertise data 0x180")


if __name__ == "__main__":
    unittest.main()
