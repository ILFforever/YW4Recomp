"""Tests for runtime C code that don't need the game: compiled with the host compiler."""

from __future__ import annotations

import hashlib
import os
import random
import subprocess
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

RUNTIME = check.REPO / "runtime"
# glibc hides the POSIX names the runtime uses under -std=c11 (recomp/build.py passes the same off Windows)
POSIX = [] if sys.platform == "win32" else ["-D_GNU_SOURCE"]


def sdl3(folder: Path) -> tuple[list[str], list[str]] | None:
    """SDL3 for a test program built in `folder`: (compiler flags, what to link), or None when this system has
    none (the test is skipped). Windows: the pinned package recomp.build uses, in the owner's work folder when
    there is a config, else a folder of its own under the temp folder (GitHub has no config); its DLL is copied
    next to the program. Elsewhere: the system's, by pkg-config."""
    if sys.platform != "win32":
        try:
            pc = lambda *a: subprocess.run(["pkg-config", *a, "sdl3"], capture_output=True, text=True,
                                           check=True).stdout.split()
            return pc("--cflags"), pc("--libs")
        except (subprocess.CalledProcessError, FileNotFoundError):
            return None
    from types import SimpleNamespace
    from tools.yw4 import config, deps
    try:
        cfg = config.load(require_exefs=False)
    except config.ConfigError:
        cfg = SimpleNamespace(work_dir=Path(tempfile.gettempdir()) / "yw4_test_deps")
    sdl = deps.fetch_sdl(cfg)
    shutil.copy2(sdl / "bin" / "SDL3.dll", folder / "SDL3.dll")
    return [f"-I{sdl / 'include'}"], [str(sdl / "lib" / "libSDL3.dll.a")]

SHA_DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "yw4load.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) return 1;
    char out[65];
    yw4_sha256_hex(b, (size_t)n, out);
    puts(out);
    return 0;
}
"""


class Sha256Test(unittest.TestCase):
    """The runtime's version lock hashes main.bin itself; it must agree with hashlib."""

    def test_matches_hashlib(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(SHA_DRIVER)
            exe = t / "sha.exe"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", f"-I{RUNTIME / 'include'}", "-o", str(exe),
                            str(t / "drv.c"), str(RUNTIME / "src" / "sha256.c")], check=True, capture_output=True)
            rng = random.Random(1)
            # lengths around the 55/56/64-byte padding boundaries, plus a big one
            for n in (0, 1, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 1000, 100_003):
                data = bytes(rng.getrandbits(8) for _ in range(n))
                (t / "in.bin").write_bytes(data)
                got = subprocess.run([str(exe), str(t / "in.bin")], capture_output=True, text=True, check=True)
                self.assertEqual(got.stdout.strip(), hashlib.sha256(data).hexdigest(), f"length {n}")


HEAP_DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#define REGION (64u << 20)
#define SLOTS 4000
static unsigned long long rng = 88172645463325252ull;
static unsigned rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (unsigned)rng; }
static struct { unsigned char *p; size_t n; unsigned char fill; } s[SLOTS];
#define FAIL(...) do { printf(__VA_ARGS__); puts(""); return 1; } while (0)
static int check_live(void) {  /* contents intact, no overlaps (sorted sweep) */
    static int idx[SLOTS]; int k = 0;
    for (int i = 0; i < SLOTS; i++) if (s[i].p) {
        for (size_t j = 0; j < s[i].n; j++) if (s[i].p[j] != s[i].fill) return -1;
        idx[k++] = i;
    }
    for (int a = 1; a < k; a++) for (int b = a; b > 0 && s[idx[b-1]].p > s[idx[b]].p; b--) { int t = idx[b]; idx[b] = idx[b-1]; idx[b-1] = t; }
    for (int a = 1; a < k; a++) if (s[idx[a-1]].p + s[idx[a-1]].n > s[idx[a]].p) return -2;
    return 0;
}
int main(void) {
    unsigned char *region = malloc(REGION + 64);
    Yw4Heap *h = yw4_heap_create(region + 3, REGION);  /* unaligned on purpose */
    if (!h) FAIL("create failed");
    size_t empty = yw4_heap_total_free(h);
    if (yw4_heap_largest_free(h) != empty) FAIL("fresh heap: largest %zu != free %zu", yw4_heap_largest_free(h), empty);
    for (int step = 0; step < 300000; step++) {
        int i = rnd() % SLOTS;
        unsigned op = rnd() % 8;
        size_t n = (rnd() % 4 == 0) ? rnd() % 200000 : rnd() % 300;
        if (!s[i].p && op < 6) {
            size_t align = (op == 5) ? (size_t)1 << (rnd() % 13) : 16;
            unsigned char *q = yw4_heap_alloc(h, n, align);
            if (!q) continue;
            if ((size_t)q % (align < 16 ? 16 : align)) FAIL("misaligned %p align %zu", (void *)q, align);
            s[i].p = q; s[i].n = n; s[i].fill = (unsigned char)rnd();
            memset(q, s[i].fill, n);
        } else if (s[i].p && op < 4) {
            if (yw4_heap_free(h, s[i].p)) FAIL("free of live block refused");
            if (yw4_heap_free(h, s[i].p) == 0) FAIL("double free accepted");
            s[i].p = NULL;
        } else if (s[i].p) {
            unsigned char *q = yw4_heap_realloc(h, s[i].p, n);
            if (!q) continue;
            for (size_t j = 0; j < (n < s[i].n ? n : s[i].n); j++) if (q[j] != s[i].fill) FAIL("realloc lost data");
            s[i].p = q; s[i].n = n; memset(q, s[i].fill, n);
        }
        if (step % 20000 == 0) {
            int r = check_live();
            if (r) FAIL("step %d: %s", step, r == -1 ? "contents corrupted" : "blocks overlap");
            if (yw4_heap_largest_free(h) > yw4_heap_total_free(h)) FAIL("largest > total free");
        }
    }
    if (check_live()) FAIL("final check failed");
    if (yw4_heap_free(h, region + 4096 + 16) == 0) FAIL("stray pointer accepted");
    for (int i = 0; i < SLOTS; i++) if (s[i].p && yw4_heap_free(h, s[i].p)) FAIL("final free refused");
    if (yw4_heap_total_free(h) != empty || yw4_heap_largest_free(h) != empty)
        FAIL("not fully merged: free %zu largest %zu, expected %zu", yw4_heap_total_free(h), yw4_heap_largest_free(h), empty);
    if (yw4_heap_alloc(h, empty, 16) == NULL) FAIL("whole heap not allocatable");
    if (yw4_heap_alloc(h, 1, 16) != NULL) FAIL("allocation from a full heap");
    puts("ok");
    return 0;
}
"""


class HeapTest(unittest.TestCase):
    """The allocator behind nn::mem::StandardAllocator (runtime/src/heap.c, decision 0011)."""

    def test_random_operations(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(HEAP_DRIVER)
            exe = t / "heap.exe"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", f"-I{RUNTIME / 'include'}",
                            f"-I{RUNTIME / 'src'}", "-o", str(exe), str(t / "drv.c"), str(RUNTIME / "src" / "heap.c")],
                           check=True, capture_output=True)
            got = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(got.stdout.strip(), "ok")


STRING_DRIVER = r"""
#include <stdio.h>
#include <string.h>
#include "hle.h"
static CPUState c;
static long long call(GuestFn f, uint64_t a, uint64_t b, uint64_t n) {
    c.x[0] = a; c.x[1] = b; c.x[2] = n; f(&c); return (long long)c.x[0];
}
#define S(p) ((uint64_t)(uintptr_t)(p))
#define EXPECT(e, want) do { long long g_ = (e); if (g_ != (want)) { printf("%s = %lld, want %lld\n", #e, g_, (long long)(want)); return 1; } } while (0)
int main(void) {
    /* musl returns the byte difference, as unsigned chars */
    EXPECT(call(hle_libc_strcmp, S("abc"), S("abd"), 0), 'c' - 'd');
    EXPECT(call(hle_libc_strcmp, S("\xff"), S("a"), 0), 0xff - 'a');
    EXPECT(call(hle_libc_strcmp, S("ab"), S("abc"), 0), -'c');
    EXPECT(call(hle_libc_memcmp, S("a\x80"), S("a\x01"), 2), 0x7f);
    EXPECT(call(hle_libc_memcmp, S("xyz"), S("abc"), 0), 0);
    EXPECT(call(hle_libc_strncmp, S("abcx"), S("abcy"), 3), 0);
    EXPECT(call(hle_libc_strncmp, S("abcx"), S("abcy"), 4), 'x' - 'y');
    EXPECT(call(hle_libc_strncmp, S("a"), S("b"), 0), 0);
    EXPECT(call(hle_libc_strcasecmp, S("HeLLo"), S("hello"), 0), 0);
    EXPECT(call(hle_libc_strcasecmp, S("A"), S("b"), 0), 'a' - 'b');
    /* "C" locale ctype: nothing above 127, EOF in no class */
    EXPECT(call(hle_libc_isspace, 0xa0, 0, 0), 0);
    EXPECT(call(hle_libc_isspace, '\v', 0, 0), 1);
    EXPECT(call(hle_libc_isalnum, '@', 0, 0), 0);
    EXPECT(call(hle_libc_isalnum, 'Z', 0, 0), 1);
    EXPECT(call(hle_libc_ispunct, '~', 0, 0), 1);
    EXPECT(call(hle_libc_ispunct, ' ', 0, 0), 0);
    EXPECT(call(hle_libc_isxdigit, 'g', 0, 0), 0);
    EXPECT(call(hle_libc_isdigit, (uint32_t)-1, 0, 0), 0);
    EXPECT(call(hle_libc_toupper, 0xe9, 0, 0), 0xe9);
    EXPECT(call(hle_libc_tolower, 'Q', 0, 0), 'q');
    /* integers: guest long is 64-bit; atoi wraps like musl */
    EXPECT(call(hle_libc_atoi, S("  -42z"), 0, 0), -42);
    EXPECT(call(hle_libc_atoi, S("2147483648"), 0, 0), -2147483647 - 1);
    EXPECT(call(hle_libc_abs, (uint32_t)-7, 0, 0), 7);
    char *end = 0;
    EXPECT(call(hle_libc_strtol, S("0x7fffffffff!"), S(&end), 0), 0x7fffffffffLL);
    EXPECT(*end, '!');
    EXPECT(call(hle_libc_strtoul, S("-1"), 0, 10), -1);
    EXPECT(call(hle_libc_strtol, S("99999999999999999999"), 0, 10), 0x7fffffffffffffffLL);
    call(hle_libc_errno_location, 0, 0, 0);
    EXPECT(*(int *)(uintptr_t)c.x[0], 34);
    char buf[] = "a,,b;c";
    EXPECT(call(hle_libc_strtok, S(buf), S(",;"), 0), S(buf));
    EXPECT(call(hle_libc_strtok, 0, S(",;"), 0), S(buf + 3));
    EXPECT(call(hle_libc_strtok, 0, S(",;"), 0), S(buf + 5));
    EXPECT(call(hle_libc_strtok, 0, S(",;"), 0), 0);
    EXPECT(call(hle_libc_strnlen, S("abcdef"), 4, 0), 4);
    unsigned char m[8] = {0};
    EXPECT(call(hle_libc_memset_s, S(m), 4, 0x55) , 0);  /* x3 = 0 here: n = 0 */
    c.x[0] = S(m); c.x[1] = 4; c.x[2] = 0x55; c.x[3] = 8; hle_libc_memset_s(&c);
    EXPECT((long long)c.x[0], 22);
    EXPECT(m[3] == 0x55 && m[4] == 0, 1);
    puts("ok");
    return 0;
}
"""


class StringTest(unittest.TestCase):
    """C library functions where musl's exact result is reproduced (hle_string.c, decision 0012)."""

    def test_musl_conventions(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(STRING_DRIVER)
            exe = t / "str.exe"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", f"-I{RUNTIME / 'include'}",
                            f"-I{RUNTIME / 'src'}", "-o", str(exe), str(t / "drv.c"),
                            str(RUNTIME / "src" / "hle_string.c")], check=True, capture_output=True)
            got = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(got.stdout.strip(), "ok")


if __name__ == "__main__":
    unittest.main()


ROMFS_DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "romfs.h"
int main(int argc, char **argv) {
    if (romfs_open(argv[1])) return 1;
    uint64_t n = romfs_size();
    unsigned char *img = malloc(n);
    /* read in odd-sized pieces, so reads cross file and padding boundaries */
    for (uint64_t at = 0; at < n;) {
        uint64_t k = n - at < 37 ? n - at : 37;
        if (romfs_read(at, img + at, k)) return 2;
        at += k;
    }
    FILE *out = fopen(argv[2], "wb");  /* not stdout: Windows text mode would change the bytes */
    if (!out || fwrite(img, 1, n, out) != n) return 3;
    fclose(out);
    return 0;
}
"""


def romfs_lookup(img: bytes, path: str) -> bytes | None:
    """Finds a file the way the game does: through the RomFS hash tables (independent of romfs.c)."""
    import struct as st
    hv = st.unpack_from("<10Q", img, 0)
    dhash, dhash_size, dmeta, _, fhash, fhash_size, fmeta, _, data = hv[1], hv[2], hv[3], hv[4], hv[5], hv[6], hv[7], hv[8], hv[9]

    def h(parent: int, name: bytes) -> int:
        x = parent ^ 123456789
        for c in name:
            x = (((x >> 5) | (x << 27)) & 0xFFFFFFFF) ^ c
        return x

    def find(table, nbuckets, meta, parent, name, entry_size):
        e = st.unpack_from("<I", img, table + 4 * (h(parent, name) % nbuckets))[0]
        while e != 0xFFFFFFFF:
            off = meta + e
            p = st.unpack_from("<I", img, off)[0]
            next_ = st.unpack_from("<I", img, off + entry_size - 8)[0]
            nl = st.unpack_from("<I", img, off + entry_size - 4)[0]
            if p == parent and img[off + entry_size:off + entry_size + nl] == name:
                return e, off
            e = next_
        return None

    parts = path.encode().split(b"/")
    parent = 0
    for d in parts[:-1]:
        r = find(dhash, dhash_size // 4, dmeta, parent, d, 0x18)
        if not r:
            return None
        parent = r[0]
    r = find(fhash, fhash_size // 4, fmeta, parent, parts[-1], 0x20)
    if not r:
        return None
    doff, size = st.unpack_from("<QQ", img, r[1] + 8)
    return img[data + doff:data + doff + size]


def cfg(entries):  # Level-5 cfg.bin: (name, values), a value a string or an int
    import struct as st
    import zlib
    strs, body = b"", b""
    for name, vals in entries:
        types, raw = bytearray((len(vals) + 3) // 4), []
        for i, v in enumerate(vals):
            if isinstance(v, str):
                raw.append(len(strs))
                strs += v.encode() + b"\0"
            else:
                types[i // 4] |= 1 << 2 * (i % 4)
                raw.append(v)
        head = st.pack("<IB", zlib.crc32(name.encode()), len(vals)) + types
        body += head + b"\xff" * (-len(head) % 4) + st.pack(f"<{len(raw)}I", *raw)
    return st.pack("<4I", len(entries), 16 + len(body), len(strs), 0) + body + strs


def values(b):
    import struct as st
    n, st_off, _, _ = st.unpack_from("<4I", b)
    out, p = [], 16
    for _ in range(n):
        k = b[p + 4]
        types, p = b[p + 5:], (p + 5 + (k + 3) // 4 + 3) & ~3
        raw = st.unpack_from(f"<{k}I", b, p)
        out.append([v if types[i // 4] >> 2 * (i % 4) & 3 else
                    b[st_off + v:b.index(b"\0", st_off + v)].decode() for i, v in enumerate(raw)])
        p += 4 * k
    return out


class RomfsTest(unittest.TestCase):
    """The virtual RomFS image (runtime/src/romfs.c): what the game's RomFS code would find."""

    def test_files_found_through_hash_tables(self):
        rng = random.Random(7)
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            root = t / "romfs"
            want = {}
            for path, size in [("a.bin", 0), ("b.txt", 1), ("dir1/x", 17), ("dir1/sub/deep/file.dat", 100),
                               ("dir1/sub/y", 4096 + 3), ("dir2/abcdefghijklm.n", 33), ("z/1", 15), ("z/2", 16)]:
                p = root / path
                p.parent.mkdir(parents=True, exist_ok=True)
                data = bytes(rng.getrandbits(8) for _ in range(size))
                p.write_bytes(data)
                want[path] = data
            (root / "emptydir").mkdir()
            (t / "drv.c").write_text(ROMFS_DRIVER)
            exe = t / "romfs.exe"
            # host.c: romfs.c's own lock around file reads and yw4_exit (every exit names its source line)
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", *POSIX, f"-I{RUNTIME / 'src'}", "-o", str(exe),
                            str(t / "drv.c"), str(RUNTIME / "src" / "romfs.c"), str(RUNTIME / "src" / "modmerge.c"),
                            str(RUNTIME / "src" / "diaryrows.c"), str(RUNTIME / "src" / "crankprizes.c"),
                            str(RUNTIME / "src" / "host.c"),
                            "-pthread", *(["-lwinmm"] if sys.platform == "win32" else [])],
                           check=True, capture_output=True)
            subprocess.run([str(exe), str(root), str(t / "image.bin")], capture_output=True, check=True)
            img = (t / "image.bin").read_bytes()
            self.assertEqual(int.from_bytes(img[:8], "little"), 0x50)
            for path, data in want.items():
                self.assertEqual(romfs_lookup(img, path), data, path)
            self.assertIsNone(romfs_lookup(img, "dir1/missing"))
            self.assertIsNone(romfs_lookup(img, "nodir/x"))

    def test_mods_cpk_lists_merged(self):
        """Two mods each free their own files in a copy of data/cpk_list.cfg.bin: the game sees both sets freed
        (decision 0067). One mod uses the data/-only layout; one file is listed in two archives."""
        import struct as st

        def cfg(entries):  # Level-5 cfg.bin: (path, archive or None for 0xFFFFFFFF or "" for an empty string, size)
            strs, offs = bytearray(), {}

            def s(x):
                if x not in offs:
                    offs[x] = len(strs)
                    strs.extend(x.encode() + b"\0")
                return offs[x]
            body = bytearray()
            for path, arch, size in entries:
                body += st.pack("<IB", 0x36F3E0D3, 3) + bytes([0b010000]) + b"\0\0"  # types: string, string, int
                body += st.pack("<III", s(path), 0xFFFFFFFF if arch is None else s(arch), size)
            st_off = 0x10 + len(body)
            return st.pack("<4I", len(entries), st_off, len(strs), len(offs)) + body + bytes(strs)

        def archives(b):
            n, st_off, _, _ = st.unpack_from("<4I", b)
            out, p = [], 0x10
            for _ in range(n):
                path, arch, _ = st.unpack_from("<III", b, p + 8)
                name = lambda o: b[st_off + o:b.index(b"\0", st_off + o)].decode()
                out.append((name(path), None if arch == 0xFFFFFFFF else name(arch) or None))
                p += 20
            return out

        game = [("data/a", "x.cpk", 4), ("data/b", "x.cpk", 4), ("data/b", "y.cpk", 4), ("data/c", "x.cpk", 4),
                ("data/d", "x.cpk", 4)]
        free = lambda names: [(p, "" if p in names else a, n) for p, a, n in game]
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            files = {"romfs/data/cpk_list.cfg.bin": cfg(game),
                     "mods/A mod/romfs/data/cpk_list.cfg.bin": cfg(free({"data/a", "data/b"})),
                     "mods/A mod/romfs/data/a": b"modA-longer", "mods/A mod/romfs/data/b": b"modB",
                     "mods/b_mod/data/cpk_list.cfg.bin": cfg(free({"data/c"})), "mods/b_mod/data/c": b"modC"}
            for path, data in files.items():
                (t / path).parent.mkdir(parents=True, exist_ok=True)
                (t / path).write_bytes(data)
            (t / "drv.c").write_text(ROMFS_DRIVER)
            exe = t / "romfs.exe"
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", *POSIX, f"-I{RUNTIME / 'src'}", "-o", str(exe),
                            str(t / "drv.c"), str(RUNTIME / "src" / "romfs.c"), str(RUNTIME / "src" / "modmerge.c"),
                            str(RUNTIME / "src" / "diaryrows.c"), str(RUNTIME / "src" / "crankprizes.c"),
                            str(RUNTIME / "src" / "host.c"),
                            "-pthread", *(["-lwinmm"] if sys.platform == "win32" else [])],
                           check=True, capture_output=True)
            r = subprocess.run([str(exe), str(t / "romfs"), str(t / "image.bin")], capture_output=True, text=True,
                               env={**os.environ, "YW4_MODS": str(t / "mods")})
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("b_mod: 1 files replaced, 1 added", r.stderr)  # the data/-only layout is found
            self.assertIn("2 mods' lists merged, 3 entries freed", r.stderr)
            # a loose file's listed size is the file read (A's data/a is 11 bytes, every list says 4): the game reads a
            # loose file by its entry's size (2026-11-14: a wrong one blanked the English patch's item names)
            self.assertIn("cpk_list: 1 loose files' sizes set to the files read", r.stderr)
            img = (t / "image.bin").read_bytes()
            self.assertEqual(romfs_lookup(img, "data/c"), b"modC")
            lst = romfs_lookup(img, "data/cpk_list.cfg.bin")
            sizes = {name: st.unpack_from("<I", lst, 16 + 20 * i + 16)[0]
                     for i, (name, _) in enumerate(archives(lst))}
            self.assertEqual(sizes, {"data/a": 11, "data/b": 4, "data/c": 4, "data/d": 4})
            self.assertEqual(archives(romfs_lookup(img, "data/cpk_list.cfg.bin")),
                             [("data/a", None), ("data/b", None), ("data/b", None), ("data/c", None),
                              ("data/d", "x.cpk")])

    def test_mods_data_files_merged(self):
        """Mods changing different entries of one .cfg.bin all keep their changes; two changing the same entry
        clash, the later mod's copy is used, and `--mod-clashes` names them (decision 0068)."""
        import struct as st

        def cfg(vals):  # entries of one int each: (crc, value)
            body = b"".join(st.pack("<IB", crc, 1) + bytes([0b01]) + b"\xff\xff" + st.pack("<I", v) for crc, v in vals)
            return st.pack("<4I", len(vals), 16 + len(body), 0, 0) + body

        def entries(b):
            n = st.unpack_from("<I", b)[0]
            return [st.unpack_from("<I", b, 16 + 12 * i)[0:1] + st.unpack_from("<I", b, 16 + 12 * i + 8) for i in range(n)]

        base = [(i, 100 + i) for i in range(1, 9)]
        items_a = [(c, 999 if c == 2 else v) for c, v in base]                       # A changes entry 2
        items_b = [(c, 555 if c == 6 else v) for c, v in base[:7]] + [(77, 7)] + base[7:]  # B: entry 6, adds one
        shop_a = [(c, 1 if c == 3 else v) for c, v in base]                          # A and C: both entry 3
        shop_c = [(c, 2 if c == 3 else v) for c, v in base]
        drv_clash = '#include <stdio.h>\n#include "romfs.h"\nint main(int c, char **v) { return romfs_mod_clashes(v[1], stdout); }\n'
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            files = {"romfs/data/items.cfg.bin": cfg(base), "romfs/data/shop.cfg.bin": cfg(base),
                     "romfs/data/pic.bin": b"game",
                     "mods/A/romfs/data/items.cfg.bin": cfg(items_a), "mods/A/romfs/data/shop.cfg.bin": cfg(shop_a),
                     "mods/A/romfs/data/pic.bin": b"A",
                     "mods/B/romfs/data/items.cfg.bin": cfg(items_b),
                     "mods/C/romfs/data/shop.cfg.bin": cfg(shop_c), "mods/C/romfs/data/pic.bin": b"C"}
            for path, data in files.items():
                (t / path).parent.mkdir(parents=True, exist_ok=True)
                (t / path).write_bytes(data)
            (t / "drv.c").write_text(ROMFS_DRIVER)
            (t / "clash.c").write_text(drv_clash)
            names = ("romfs.c", "modmerge.c", "diaryrows.c", "crankprizes.c", "host.c")
            srcs = [str(RUNTIME / "src" / n) for n in names]
            libs = ["-pthread", *(["-lwinmm"] if sys.platform == "win32" else [])]
            for drv, exe in (("drv.c", "romfs.exe"), ("clash.c", "clash.exe")):
                subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", *POSIX, f"-I{RUNTIME / 'src'}", "-o",
                                str(t / exe), str(t / drv), *srcs, *libs], check=True, capture_output=True)
            env = {**os.environ, "YW4_MODS": str(t / "mods")}
            r = subprocess.run([str(t / "romfs.exe"), str(t / "romfs"), str(t / "image.bin")], capture_output=True,
                               text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn("data/items.cfg.bin: merged from 2 mods", r.stderr)
            self.assertIn("data/shop.cfg.bin: A and C change the same entries, C's copy is used", r.stderr)
            img = (t / "image.bin").read_bytes()
            want = [(c, 999 if c == 2 else 555 if c == 6 else v) for c, v in base[:7]] + [(77, 7)] + base[7:]
            self.assertEqual(entries(romfs_lookup(img, "data/items.cfg.bin")), want)
            self.assertEqual(entries(romfs_lookup(img, "data/shop.cfg.bin")), shop_c)
            r = subprocess.run([str(t / "clash.exe"), str(t / "romfs")], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(sorted(r.stdout.splitlines()),
                             ["clash\tdata/pic.bin\tA\tC", "clash\tdata/shop.cfg.bin\tA\tC"])

    def test_post_game_prizes(self):
        """The "Post-game prizes" cheat (decision 0074): only the story's end is taken off the Crank-a-kai's prizes, in
        a mod's copy of the table too, and the table is freed from its archive in the list."""
        table = "data/common/gamedata/capsule/capsule_config.cfg.bin"
        story, chapter = "AAAAABgFNSo9RUMACgEoAAYCNCy4aiUyAAAAAXg=", "AAAAABgFNb4EpZgACgEoAAYCNA3hFXcyAAAA/3g="

        prize = "CPSL_PRIZE_TABLE_INFO_DATA"
        game = [(prize, [1, 20, 0, 0, 0]), (prize, [2, 20, 0, 0, story]), (prize, [3, 20, 0, 0, chapter]),
                ("SOMETHING_ELSE", [4, 20, 0, 0, story])]
        mod = [game[0], (prize, [2, 99, 0, 0, story]), *game[2:]]
        listed = lambda arch: cfg([("CPK_ITEM", ["data/other", "x.cpk", 4]),
                                   ("CPK_ITEM", [table, arch, len(cfg(game))])])
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            files = {f"romfs/{table}": cfg(game), "romfs/data/cpk_list.cfg.bin": listed("x.cpk"),
                     f"mods/Weights/romfs/{table}": cfg(mod), "mods/Weights/romfs/data/cpk_list.cfg.bin": listed("")}
            for path, data in files.items():
                (t / path).parent.mkdir(parents=True, exist_ok=True)
                (t / path).write_bytes(data)
            (t / "drv.c").write_text(ROMFS_DRIVER)
            exe = t / "romfs.exe"
            names = ("romfs.c", "modmerge.c", "diaryrows.c", "crankprizes.c", "host.c")
            srcs = [str(RUNTIME / "src" / n) for n in names]
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", *POSIX, f"-I{RUNTIME / 'src'}", "-o", str(exe),
                            str(t / "drv.c"), *srcs, "-pthread", *(["-lwinmm"] if sys.platform == "win32" else [])],
                           check=True, capture_output=True)

            def start(**env):
                r = subprocess.run([str(exe), str(t / "romfs"), str(t / "image.bin")], capture_output=True, text=True,
                                   env={**os.environ, "YW4_MODS": "none", **env})
                self.assertEqual(r.returncode, 0, r.stderr)
                img = (t / "image.bin").read_bytes()
                return (values(romfs_lookup(img, table)), values(romfs_lookup(img, "data/cpk_list.cfg.bin"))[1][1],
                        "cheat: post-game prizes on" in r.stderr)

            as_it_was = ([v for _, v in game], "x.cpk", False)
            self.assertEqual(start(), as_it_was)
            self.assertEqual(start(YW4_CHEAT_PRIZES="0"), as_it_was)
            self.assertEqual(start(YW4_CHEAT_PRIZES="1", YW4_CHEATS="0"), as_it_was)
            unlocked = [[1, 20, 0, 0, 0], [2, 20, 0, 0, 0], [3, 20, 0, 0, chapter], [4, 20, 0, 0, story]]
            self.assertEqual(start(YW4_CHEAT_PRIZES="1"), (unlocked, "", True))
            unlocked[1][1] = 99  # the mod's weight is kept
            self.assertEqual(start(YW4_CHEAT_PRIZES="1", YW4_MODS=str(t / "mods")), (unlocked, "", True))
            # a table where nothing waits for the story (a mod that unlocks it all) stays as it is
            (t / "romfs" / table).write_bytes(cfg([game[0], game[2]]))
            self.assertEqual(start(YW4_CHEAT_PRIZES="1"), ([game[0][1], game[2][1]], "x.cpk", False))


    def test_ark_scan_message(self):
        """Ark Scan's error with no NFC reader says it isn't supported (issue #52), also with the Diary's slots off,
        and a language without the line, or with a mod's own words in it, stays as it is."""
        def text(line, line_id=0xf9868d36):
            b = cfg([("TEXT_INFO", [line_id, 0, line]), ("TEXT_INFO", [7, 0, "another"])])
            return b + b"\xff" * (-len(b) % 16)

        path = "data/common/text/{}/system_text.cfg.bin".format
        langs = {"ja": text("NFC\u30c7\u30d0\u30a4\u30b9\u304c\u3000[\u898b/\u307f]\u3064\u304b\u308a\u307e\u305b\u3093\u3067\u3057\u305f\u3002"),
                 "zh_hans": text("\u6ca1\u6709\u627e\u5230NFC\u8bbe\u5907\u3002"), "zh_hant": text("\u627e\u4e0d\u5230NFC\u88dd\u7f6e\u3002"),
                 "en": text("NFC device not found."), "de": text("NFC device not found.", 5), "fr": text("A mod's words")}
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            files = {f"romfs/{path(k)}": b for k, b in langs.items()}
            files["romfs/data/cpk_list.cfg.bin"] = cfg(
                [("CPK_ITEM", ["data/other", "x.cpk", 4])] + [("CPK_ITEM", [path(k), "", len(b)]) for k, b in langs.items()])
            for name, data in files.items():
                (t / name).parent.mkdir(parents=True, exist_ok=True)
                (t / name).write_bytes(data)
            (t / "drv.c").write_text(ROMFS_DRIVER)
            exe = t / "romfs.exe"
            srcs = [str(RUNTIME / "src" / n) for n in ("romfs.c", "modmerge.c", "diaryrows.c", "crankprizes.c", "host.c")]
            subprocess.run([check.host_cc(), "-std=c11", "-O1", "-Wall", *POSIX, f"-I{RUNTIME / 'src'}", "-o", str(exe),
                            str(t / "drv.c"), *srcs, "-pthread", *(["-lwinmm"] if sys.platform == "win32" else [])],
                           check=True, capture_output=True)
            for slots in ("1", "0"):
                r = subprocess.run([str(exe), str(t / "romfs"), str(t / "image.bin")], capture_output=True, text=True,
                                   env={**os.environ, "YW4_MODS": "none", "YW4_DIARY_SLOTS": slots})
                self.assertEqual(r.returncode, 0, r.stderr)
                img = (t / "image.bin").read_bytes()
                got = {k: values(romfs_lookup(img, path(k))) for k in langs}
                self.assertEqual(got["en"][0][2], "Ark Scan isn't supported\\nin this version.")
                self.assertIn("[\u5bfe\u5fdc/\u305f\u3044\u304a\u3046]\u3057\u3066\u3044\u307e\u305b\u3093", got["ja"][0][2])
                self.assertIn("\u4e0d\u652f\u6301", got["zh_hans"][0][2])
                self.assertIn("\u672a\u652f\u63f4", got["zh_hant"][0][2])
                self.assertEqual([got["de"][0][2], got["fr"][0][2]], ["NFC device not found.", "A mod's words"])
                self.assertTrue(all(v[1][2] == "another" for v in got.values()))


SWKBD_DRIVER = r"""
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "yw4cpu.h"

typedef void (*GuestFn)(CPUState *ctx);

static int prompt_step = 0;
static char last_message_title[128];
static char last_message_body[128];
static int message_shown = 0;

void gamemenu_prompt_options(int min_chars, int cancel) {}
void gamemenu_prompt_begin(const char *title, int max_chars, const char *fallback) {}
int gamemenu_prompt_take(char *out, size_t n) {
    if (message_shown) {
        message_shown = 0;
        return 1; /* message dismissed */
    }
    if (prompt_step == 0) {
        prompt_step++;
        if (out) snprintf(out, n, "BadName");
        return 1;
    }
    if (prompt_step == 1) {
        prompt_step++;
        if (out) snprintf(out, n, "GoodName");
        return 1;
    }
    return 0;
}
void gamemenu_message_begin(const char *title, const char *body) {
    message_shown = 1;
    strncpy(last_message_title, title, sizeof(last_message_title) - 1);
    strncpy(last_message_body, body, sizeof(last_message_body) - 1);
}
int window_repaint(int force) { return 0; }
void host_sleep_ns(int64_t ns) {}
/* the main characters' default names (main_name_for): a translation mod's chara_text, or none */
static const char *mod_chara_text;
const char *romfs_host_path(const char *path) {
    return mod_chara_text && !strcmp(path, "data/common/text/ja/chara_text.cfg.bin") ? mod_chara_text : NULL;
}

static uint64_t last_user_arg;
static char last_checked_text[128];
static uint64_t last_string_size;

static void mock_callback(CPUState *ctx) {
    last_user_arg = ctx->x[0];
    void *str_ptr = *(void **)ctx->x[2];
    last_string_size = *(uint64_t *)((uintptr_t)ctx->x[2] + 8);
    strncpy(last_checked_text, (const char *)str_ptr, sizeof(last_checked_text) - 1);
    if (strcmp(last_checked_text, "BadName") == 0) {
        ctx->x[0] = 1; /* rejected */
    } else {
        ctx->x[0] = 0; /* accepted */
    }
}

GuestFn yw4_resolve(uint64_t target) {
    if (target == 0x12345678) return mock_callback;
    return NULL;
}
int yw4_replay_done;  /* svc_hid.c */
/* the Diary's New Game slot picker (savefs.c): not tested here */
void savefs_new_game_naming(const char *token, int girl) { (void)token; (void)girl; }

#include "swkbd.c"

/* the loader's module table: the typed-name hook (decision 0066) reads main's base from it */
static uint64_t main_base;
const Yw4Module yw4_modules[] = { { .name = "main", .base = &main_base } };

/* main_name_for reads its names once per run, so each case is its own run: argv[1] "mod" (argv[2] a file laid
 * out as the English patch's: 0xFF filler, six names, Neptuna, the six tokens) or "none" (the Japanese names). */
static int names_test(int argc, char **argv) {
    if (!strcmp(argv[1], "mod")) {
        if (argc < 3) return 30;
        mod_chara_text = argv[2];
        if (strcmp(main_name_for("<NAME_KETA_8888>") ?: "", "Nate")) return 31;
        if (strcmp(main_name_for("<NAME_NATSUME_8>") ?: "", "Summer")) return 32;
        if (strcmp(main_name_for("<NAME_TOUMA_888>") ?: "", "Touma")) return 33;  /* the first, after the filler */
        if (strcmp(main_name_for("<NAME_FUMI_8888>") ?: "", "Katie")) return 34;
    } else {
        if (strcmp(main_name_for("<NAME_KETA_8888>") ?: "", "ケータ")) return 35;
        if (strcmp(main_name_for("<NAME_FUMI_8888>") ?: "", "フミ")) return 36;
    }
    if (main_name_for("<ITEM_NAME>")) return 37;  /* not a main character's token */
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) return names_test(argc, argv);
    CPUState c = {0};
    uint8_t a[0x500] = {0};
    char buf[256] = {0};
    uint64_t out_struct[2] = { (uint64_t)(uintptr_t)buf, sizeof(buf) };

    c.x[0] = (uint64_t)(uintptr_t)out_struct;
    c.x[1] = (uint64_t)(uintptr_t)a;

    CPUState c_replay = c;  /* 4b's own calls */

    /* 1. With textcheck disabled */
    a[0x3d0] = 0;
    *(uint64_t *)(a + 0x3d8) = 0x12345678;
    if (check_name(&c, a, "BadName", 1, 8) != 0) return 1;

    /* 2. With textcheck enabled, valid name */
    a[0x3d0] = 1;
    *(uint64_t *)(a + 0x4e0) = 0xbeefcafe;
    a[0x3bd] = 1;
    if (check_name(&c, a, "GoodName", 1, 8) != 0) return 2;
    if (last_user_arg != 0xbeefcafe) return 3;
    if (strcmp(last_checked_text, "GoodName") != 0) return 4;
    if (last_string_size != 8) return 5;
    if (out_struct[1] != sizeof(buf)) return 6;

    /* 3. With textcheck enabled, rejected name */
    if (check_name(&c, a, "BadName", 1, 8) != 1) return 7;
    if (strcmp(last_checked_text, "BadName") != 0) return 8;
    if (out_struct[1] != sizeof(buf)) return 9;

    /* 4. Full interactive ShowKeyboard flow with initial rejection and retry */
    prompt_step = 0;
    memset(buf, 0, sizeof(buf));
    *(int32_t *)(a + 0x3ac) = 8; /* max */
    yw4_swkbd_ShowKeyboard(&c);
    if (c.x[0] != 0) return 10; /* ShowKeyboard should succeed after retry */
    if (strcmp(buf, "GoodName") != 0) return 11;
    if (strcmp(last_message_body, "This name cannot be used.") != 0) return 12;

    /* 4b. A replay answers at once while it plays; when it has handed over to the player, the popup asks */
    static char replay_env[] = "YW4_REPLAY=load_save.txt", replay_off[] = "YW4_REPLAY=";
    putenv(replay_env);
    prompt_step = 0;
    memset(buf, 0, sizeof(buf));
    yw4_swkbd_ShowKeyboard(&c_replay);
    if (c_replay.x[0] != 0 || strcmp(buf, "Nate") != 0 || prompt_step != 0) return 18;
    yw4_replay_done = 1;
    memset(buf, 0, sizeof(buf));
    c_replay.x[0] = (uint64_t)(uintptr_t)out_struct;
    c_replay.x[1] = (uint64_t)(uintptr_t)a;
    yw4_swkbd_ShowKeyboard(&c_replay);
    if (c_replay.x[0] != 0 || strcmp(buf, "GoodName") != 0) return 19;
    putenv(replay_off);

    /* 5. Profanity filter native overrides */
    CPUState pf_ctx = {0};
    yw4_ngc_ProfanityFilter_Initialize(&pf_ctx);
    if (pf_ctx.x[0] != 0) return 13;
    yw4_ngc_ProfanityFilter_GetContentVersion(&pf_ctx);
    if (pf_ctx.x[0] != 1) return 14;
    int words_masked = -1;
    pf_ctx.x[1] = (uint64_t)(uintptr_t)&words_masked;
    yw4_ngc_ProfanityFilter_MaskProfanityWordsInText_c(&pf_ctx);
    if (pf_ctx.x[0] != 0 || words_masked != 0) return 15;
    uint32_t check_res[2] = {99, 99};
    pf_ctx.x[1] = (uint64_t)(uintptr_t)check_res;
    pf_ctx.x[4] = 2;
    yw4_ngc_ProfanityFilter_CheckProfanityWords_c(&pf_ctx);
    if (pf_ctx.x[0] != 0 || check_res[0] != 0 || check_res[1] != 0) return 16;
    yw4_ngc_ProfanityFilter_Finalize(&pf_ctx);
    if (pf_ctx.x[0] != 0) return 17;

    return 0;
}
"""


class SwkbdCheckTest(unittest.TestCase):
    """The software keyboard text check callback (runtime/src/swkbd.c)."""

    def test_text_check_callback(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(SWKBD_DRIVER, encoding="utf-8")
            exe = t / "swkbd_test.exe"
            subprocess.run([check.host_cc(), "-std=gnu17", "-O1", "-Wall",
                            f"-I{RUNTIME / 'include'}", f"-I{RUNTIME / 'src'}",
                            f"-I{check.REPO / 'third_party' / 'vulkan' / 'include'}",
                            *POSIX,
                            "-o", str(exe), str(t / "drv.c")], check=True, capture_output=True)
            got = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            self.assertEqual(got.returncode, 0)
            # the default names: a translation mod's file (the English patch's layout, made up here), then none
            names = [b"Touma", b"Summer", b"Akinori", b"Shin", b"Nate", b"Katie", b"Neptuna"]
            tokens = [b"<NAME_TOUMA_888>", b"<NAME_NATSUME_8>", b"<NAME_AKINORI_8>", b"<NAME_SHIN_8888>",
                      b"<NAME_KETA_8888>", b"<NAME_FUMI_8888>"]
            chara = t / "chara_text.cfg.bin"
            chara.write_bytes(b"\x00" * 16 + b"\xff\xff\xff" + b"\x00".join(names + tokens) + b"\x00Dad\x00")
            for args in (["mod", str(chara)], ["none"]):
                got = subprocess.run([str(exe), *args], capture_output=True, text=True)
                self.assertEqual(got.returncode, 0, f"{args[0]}: {got.stderr}")


HID_VIBRATION_DRIVER = r"""
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "ipc.h"
#include "hle.h"
#include "host.h"
#include "kernel.h"

/* what svc_hid.c hands the window (decision 0058): each band's amplitude (0..1) and frequency */
static float last_low, last_freq_low, last_high, last_freq_high;
static int rumble_calls;

void window_vibration(float amp_low, float freq_low, float amp_high, float freq_high) {
    last_low = amp_low, last_freq_low = freq_low;
    last_high = amp_high, last_freq_high = freq_high;
    rumble_calls++;
}
static int near(float a, float b) { return fabsf(a - b) < 1e-4f; }

void window_input(uint64_t *buttons, int32_t sticks[4]) {}
void host_lock(HostLock *l) {}
void host_unlock(HostLock *l) {}
uint64_t window_input_reads(void) { return 0; }
void window_input_read_replayed(void) {}
int window_paused(void) { return 0; }
int yw4_frame_clock_kept(void) { return 0; }
uint64_t window_pause_buttons(void) { return 0; }
void settings_legacy_action(int a) {}
int settings_legacy_open(void) { return 0; }
int gamemenu_open(void) { return 0; }
void textin_type(const char *t) {}
int bindings_capture_axis(int axis, int16_t val) { return 0; }
void used_pad(int p) {}
void panel_pad_stick(void) {}
void panel_pad_triggers(void) {}
KSharedMemory *yw4_shared_memory_new(size_t size, void (*on_map)(KSharedMemory *), uint32_t *handle) { return NULL; }
void yw4_handle_close(uint32_t handle) {}
KEvent *yw4_event_new(uint32_t *handle) { return NULL; }
void gpu_request_trace(int draws) {}
void gpu_request_dump(void) {}
void shadow_toggle(void) {}

Service *ipc_service_new(const char *name, ServiceHandler handler, void *state) { return NULL; }
void ipc_unimplemented(Service *s, IpcRequest *req, IpcResponse *resp) {}
void ipc_return_object(IpcResponse *resp, Service *s) {}

#include "svc_hid.c"

int main(void) {
    Service s = {"hid", svc_hid, NULL, 1};
    IpcResponse resp = {0};

    /* 1. Test SendVibrationValues (cmd 206) with stereo left/right actuators */
    uint32_t handles[2] = {
        0x00010001, /* style 1, npad 0 (player 1), device 1 (left) */
        0x00020001  /* style 1, npad 0 (player 1), device 2 (right) */
    };
    VibrationValue vals[2] = {
        { 0.5f, 160.0f, 0.2f, 320.0f },
        { 0.8f, 160.0f, 0.4f, 320.0f }
    };
    IpcRequest req206 = {0};
    req206.cmd = 206;
    req206.nx = 2;
    req206.x[0].addr = (uint64_t)(uintptr_t)handles;
    req206.x[0].size = sizeof(handles);
    req206.x[1].addr = (uint64_t)(uintptr_t)vals;
    req206.x[1].size = sizeof(vals);

    rumble_calls = 0;
    svc_hid(&s, &req206, &resp);

    /* the stronger amplitude of the two devices per band, the bands' frequencies as sent */
    if (rumble_calls != 1) return 1;
    if (!near(last_low, 0.8f)) return 2;
    if (!near(last_high, 0.4f)) return 3;
    if (!near(last_freq_low, 160.0f) || !near(last_freq_high, 320.0f)) return 4;

    /* 2. Test stopping vibration (zero amplitude) */
    vals[0].amp_low = 0.0f; vals[0].amp_high = 0.0f;
    vals[1].amp_low = 0.0f; vals[1].amp_high = 0.0f;
    svc_hid(&s, &req206, &resp);
    if (last_low != 0 || last_high != 0) return 5;

    /* 3. Test player 2 handle ignored */
    uint32_t p2_handle = 0x00010101; /* npad 1 (player 2) */
    VibrationValue p2_val = { 1.0f, 160.0f, 1.0f, 320.0f };
    req206.x[0].addr = (uint64_t)(uintptr_t)&p2_handle;
    req206.x[0].size = sizeof(p2_handle);
    req206.x[1].addr = (uint64_t)(uintptr_t)&p2_val;
    req206.x[1].size = sizeof(p2_val);
    svc_hid(&s, &req206, &resp);
    if (last_low != 0 || last_high != 0) return 6;

    /* 4. Test SendVibrationValue (cmd 201, singular) */
    uint8_t raw201[32] = {0};
    *(uint32_t *)(raw201 + 0) = 0x00010001; /* player 1, device 1 */
    VibrationValue *v201 = (VibrationValue *)(raw201 + 4);
    v201->amp_low = 0.6f;
    v201->amp_high = 0.3f;
    IpcRequest req201 = {0};
    req201.cmd = 201;
    req201.data = raw201;
    req201.data_size = 28;
    svc_hid(&s, &req201, &resp);
    if (!near(last_low, 0.6f)) return 7;
    if (!near(last_high, 0.3f)) return 8;

    return 0;
}
"""


BINDINGS_TEST_STUBS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

#include <SDL3/SDL.h>
#include "yw4load.h"
#include "window.h"

static int battle_state;
int battle_active(void) { return battle_state; }
static int busters_state, menu_open;
int battle_busters(void) { return busters_state; }
int mousemenu_open(void) { return menu_open; }
static int stage_state;
int battle_stage(void) { return battle_state ? stage_state : 0; }
void settings_save(void) {}
void host_lock(HostLock *l) { (void)l; }  /* one thread here: bindings.c's sets_lock */
void host_unlock(HostLock *l) { (void)l; }
void window_mouse_motion(float *dx, float *dy) { *dx = 0; *dy = 0; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *gamepad) { return SDL_GAMEPAD_TYPE_STANDARD; }
/* a made-up controller */
static bool pad_buttons[SDL_GAMEPAD_BUTTON_COUNT];
static Sint16 pad_axes[SDL_GAMEPAD_AXIS_COUNT];
bool SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button) { return pad_buttons[button]; }
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis) { return pad_axes[axis]; }
static uint64_t main_base;
const Yw4Module yw4_modules[2] = {{.base = &main_base}};

static int older_menu;
int settings_legacy_open(void) { return older_menu; }
static int last_low, last_high, last_dur, rumble_called;
static int rumble_state = 1;

int window_rumble_enabled(void) { return rumble_state; }
void window_rumble_set_enabled(int on) { rumble_state = on; }
/* the shortcut wheel's On / Off row (shortcutwheel.c) */
static int wheel_state = 1;
int swheel_enabled(void) { return wheel_state; }
void swheel_set_enabled(int on) { wheel_state = on; }
void window_rumble(uint16_t low, uint16_t high, uint32_t duration_ms) {
    last_low = low; last_high = high; last_dur = duration_ms; rumble_called++;
}
void window_rumble_test(void) { window_rumble(49152, 49152, 1000); }
#include "tegra.h"
/* the icon sheets' patch (bindings_patch_sheet) is not tested here: its GPU and texture-layout calls do nothing */
void gpu_note_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
void tegra_read_region(const TexLayout *t, const uint8_t *base, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                       uint32_t z, uint32_t w, uint32_t h, uint32_t d, uint8_t *dst) {}
void tegra_write_region(const TexLayout *t, uint8_t *base, uint32_t level, uint32_t layer, uint32_t x, uint32_t y,
                        uint32_t z, uint32_t w, uint32_t h, uint32_t d, const uint8_t *src) {}
uint64_t tegra_total_size(const TexLayout *t) { return 0; }
/* the menu and scene checks that switch the mouse's buttons (mousemenu.c, pause.c): never on here */
int scene_on_title(void) { return 0; }
int mousemenu_talking(void) { return 0; }
int mousemenu_map(void) { return 0; }
int mousemenu_naviwoof(void) { return 0; }
int mousemenu_sideways(void) { return 0; }
int mousemenu_stopwatch(void) { return 0; }
int mousemenu_dpad_menu(void) { return 0; }
int mousemenu_r_menu_camera_row(void) { return 0; }
int savefs_diary_open(void) { return 0; }
int ldn_active(void) { return 0; }
int ldn_in_room(void) { return 0; }
/* the running modes (run.c, issue #18): the Controls page's Run row; the game's own way here */
#include "run.h"
static int run_state = RUN_DEFAULT;
int run_mode(void) { return run_state; }
static int b_jump_state = 0;
int run_b_jump_only(void) { return b_jump_state; }
void run_b_jump_only_set(int on) { b_jump_state = on != 0; }
int run_b_jump_only_active(void) { return b_jump_state && run_state != RUN_DEFAULT; }
void run_mode_set(int mode) { run_state = mode; }
const char *run_mode_name(int mode) { (void)mode; return "DEFAULT"; }
const char *run_mode_save(int mode) { (void)mode; return "default"; }

#include "bindings.c"
"""


def _run_bindings_driver(case: unittest.TestCase, name: str, main_body: str) -> None:
    """Compile and run a standalone C test driver that includes bindings.c with shared stubs."""
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        src = t / f"drv_{name}.c"
        src.write_text(BINDINGS_TEST_STUBS + main_body)
        exe = t / f"{name}_test.exe"
        sdl = sdl3(t)
        if sdl is None:
            case.skipTest("no SDL3 on this system (pkg-config sdl3)")
        sdl_flags, sdl_libs = sdl
        subprocess.run([check.host_cc(), "-std=c17", "-O1", "-Wall",
                        f"-I{RUNTIME / 'include'}", f"-I{RUNTIME / 'src'}",
                        f"-I{check.REPO / 'third_party' / 'vulkan' / 'include'}",
                        *POSIX, *sdl_flags,
                        "-o", str(exe), str(src), *sdl_libs], check=True, capture_output=True)
        got = subprocess.run([str(exe)], capture_output=True, text=True)
        case.assertEqual(got.returncode, 0, got.stdout[-3000:])


class HidVibrationTest(unittest.TestCase):
    """The controller vibration handling (runtime/src/svc_hid.c)."""

    def test_vibration_routing(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t)
            (t / "drv.c").write_text(HID_VIBRATION_DRIVER)
            exe = t / "vib_test.exe"
            subprocess.run([check.host_cc(), "-std=c17", "-O1", "-Wall",
                            f"-I{RUNTIME / 'include'}", f"-I{RUNTIME / 'src'}",
                            f"-I{check.REPO / 'third_party' / 'vulkan' / 'include'}",
                            *POSIX,
                            "-o", str(exe), str(t / "drv.c")], check=True, capture_output=True)
            got = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            self.assertEqual(got.returncode, 0)

    def test_vibration_toggle(self):
        main_body = r"""
int main(void) {
    BindRow rows[64];
    int r = 0, c = 0;
    char help[256];
    int n = bindings_rows(rows, 64, &r, &c, help, sizeof(help));
    if (n < 6) return 1;
    /* rows 0-1: the mouse's sensitivities; row 2: its buttons page (bed09f1); then the vibration toggle and
     * the Nintendo icons switch (04d8bba) */
    if (strcmp(rows[3].name, "SHORTCUT WHEEL") != 0 || strcmp(rows[3].cells[0], "ON") != 0) return 22;
    if (strcmp(rows[4].group, "CONTROLLER") != 0) return 2;
    if (strcmp(rows[4].name, "VIBRATION") != 0) return 3;
    if (strcmp(rows[4].cells[0], "ON") != 0) return 4;
    if (strcmp(rows[5].name, "NINTENDO ICONS") != 0) return 21;
    /* then RUNNING, which opens a page; KEYS FOR; no Soultimate row while exploring's keys are shown */
    if (strcmp(rows[6].group, "RUNNING") != 0 || strcmp(rows[6].name, "PAGE") != 0) return 27;
    if (strcmp(rows[7].group, "KEYS FOR") != 0) return 20;
    if (strcmp(rows[8].name, "A") != 0) return 35;
    /* LIST SHOWS at the bottom, over the reset: actions to start, kept in the settings file */
    if (strcmp(rows[n - 2].name, "LIST SHOWS") != 0 || strcmp(rows[n - 2].cells[0], "ACTIONS") != 0) return 36;
    bindings_select(n - 2, 0), bindings_action(SETTINGS_ACCEPT);
    if (bindings_list_actions()) return 37;
    bindings_load_line("YW4_CONTROLS_ACTIONS", "1");
    if (!bindings_list_actions()) return 38;
    bindings_load_line("YW4_CONTROLS_ACTIONS", "0"), bindings_action(SETTINGS_CLEAR);
    if (!bindings_list_actions()) return 39;
    /* the older F1 menu: no pages, so the running rows are in its list, without LIST SHOWS */
    older_menu = 1;
    if (bindings_rows(rows, 64, &r, &c, help, sizeof(help)) != n + 1) return 40;
    if (strcmp(rows[6].name, "MODE") != 0 || strcmp(rows[8].name, "B BUTTON") != 0 || strcmp(rows[9].group, "KEYS FOR") != 0) return 41;
    older_menu = 0;
    /* the Running page: the mode, the Run key and B BUTTON (issues #18, #34), greyed out at the game's own way */
    bindings_select(6, 0), bindings_action(SETTINGS_ACCEPT);
    if (!bindings_on_run_row()) return 42;
    bindings_run_page_set(1);
    if (bindings_rows(rows, 64, &r, &c, help, sizeof(help)) != 3 || r != 0 || strcmp(rows[0].name, "MODE") != 0) return 43;
    if (!rows[1].id || strcmp(rows[1].id, "RUN") != 0 || !rows[1].disabled) return 28;
    if (strcmp(rows[2].name, "B BUTTON") != 0 || !rows[2].disabled) return 29;
    bindings_select(3, 0), bindings_action(SETTINGS_DOWN), bindings_action(SETTINGS_DOWN), bindings_action(SETTINGS_DOWN);
    if (row != B_ROW) return 44;  /* stops at its last */
    bindings_action(SETTINGS_ACCEPT);
    if (b_jump_state != 0) return 30;
    run_state = RUN_HOLD;
    bindings_action(SETTINGS_RIGHT);
    if (b_jump_state != 1) return 31;
    bindings_rows(rows, 64, &r, &c, help, sizeof(help));
    if (rows[2].disabled || strcmp(rows[2].cells[0], "JUMP ONLY") != 0) return 32;
    bindings_action(SETTINGS_CLEAR);
    if (b_jump_state != 0) return 33;
    bindings_load_line("YW4_B_JUMP_ONLY", "1");
    if (b_jump_state != 1) return 34;
    bindings_load_line("YW4_B_JUMP_ONLY", "0");
    run_state = RUN_DEFAULT;
    bindings_run_page_set(0);  /* back on the row that opened it */
    if (bindings_rows(rows, 64, &r, &c, help, sizeof(help)) != n || r != 6) return 45;

    /* the shortcut wheel's row (decision 0075): Enter turns it off and on, saved as YW4_SHORTCUT_WHEEL */
    bindings_select(3, 0);
    bindings_action(SETTINGS_ACCEPT);
    if (wheel_state != 0) return 23;
    bindings_action(SETTINGS_RIGHT);
    if (wheel_state != 1) return 24;
    bindings_load_line("YW4_SHORTCUT_WHEEL", "0");
    if (wheel_state != 0) return 25;
    bindings_load_line("YW4_SHORTCUT_WHEEL", "1");
    if (wheel_state != 1) return 26;

    /* select the vibration row and toggle off */
    bindings_select(4, 0);
    bindings_action(SETTINGS_ACCEPT);
    if (rumble_state != 0) return 5;

    /* toggle back on: should trigger 1-second rumble test */
    rumble_called = 0;
    bindings_action(SETTINGS_ACCEPT);
    if (rumble_state != 1) return 6;
    if (rumble_called != 1 || last_dur != 1000 || last_low != 49152 || last_high != 49152) return 7;

    /* test that SETTINGS_RIGHT loops from on to off to on */
    bindings_action(SETTINGS_RIGHT);
    if (rumble_state != 0) return 10;
    rumble_called = 0;
    bindings_action(SETTINGS_RIGHT);
    if (rumble_state != 1 || rumble_called != 1) return 11;

    /* test that SETTINGS_LEFT also loops */
    bindings_action(SETTINGS_LEFT);
    if (rumble_state != 0) return 12;
    rumble_called = 0;
    bindings_action(SETTINGS_LEFT);
    if (rumble_state != 1 || rumble_called != 1) return 13;

    /* load from ini line */
    bindings_load_line("YW4_RUMBLE", "0");
    if (rumble_state != 0) return 8;
    bindings_load_line("YW4_RUMBLE", "1");
    if (rumble_state != 1) return 9;

    return 0;
}
"""
        _run_bindings_driver(self, "toggle", main_body)

    def test_soultimate_button(self) -> None:
        """The Controls page's SOULTIMATE row: a combo is captured, pressed as X + A in a fight only, saved and read."""
        main_body = r"""
#define DOWN(b) (pad_buttons[SDL_GAMEPAD_BUTTON_##b] = true)
#define UP(b) (pad_buttons[SDL_GAMEPAD_BUTTON_##b] = false)
enum { A = 1 << 0, X = 1 << 2, L = 1 << 6, R = 1 << 7 };
static bool keys[SDL_SCANCODE_COUNT];
static unsigned mouse_held;
static uint64_t game(void) {  /* the buttons the game sees now */
    uint64_t b;
    int32_t s[4];
    bindings_read(keys, mouse_held, 0, 0, (SDL_Gamepad *)1, &b, s);
    return b;
}
static void sees(uint64_t want, int line) {
    uint64_t b = game();
    if (b != want) printf("line %d: %#llx, not %#llx\n", line, (unsigned long long)b, (unsigned long long)want), exit(1);
}
static void check(int ok, const char *what, int line) {
    if (!ok) printf("line %d: %s\n", line, what), exit(1);
}
#define SEES(want) sees(want, __LINE__)
#define CHECK(c) check(c, #c, __LINE__)
static BindRow rows[64];
static char help[512];
static BindRow *soul(void) {
    int r, c, n = bindings_rows(rows, 64, &r, &c, help, sizeof help);
    for (int i = 0; i < n; i++) if (rows[i].id && !strcmp(rows[i].id, "SOULTIMATE")) return &rows[i];
    return NULL;
}
static void pick(int id, int c) {  /* a row by its number, as the mouse chooses it by its place */
    int ids[NROWS], n = rows_shown(ids);
    bindings_select(place_of(id, ids, n), c);
}
static void wait_for_pad(void) { pick(SOUL_ROW, BIND_KEYS), bindings_action(SETTINGS_ACCEPT); }

int main(void) {
    battle_state = 1, stage_state = BATTLE_MAIN;
    /* battles' first row; not there while exploring's keys are shown */
    int r, c;
    CHECK(!soul());
    const int exploring_rows = bindings_rows(rows, 64, &r, &c, help, sizeof help);
    pick(SET_ROW, 0), bindings_action(SETTINGS_RIGHT);
    CHECK(bindings_rows(rows, 64, &r, &c, help, sizeof help) == exploring_rows + 1 && !strcmp(rows[r].group, "KEYS FOR"));
    CHECK(!strcmp(rows[r + 1].name, "SOULTIMATE") && !strcmp(rows[r + 2].name, "A"));
    CHECK(!strcmp(rows[exploring_rows].name, "COPY THE EXPLORING KEYS"));
    /* nothing set: the game's own X + A, and L and R as always */
    /* (shown as the keys and buttons X and A are on, not a dash) */
    CHECK(!strcmp(soul()->cells[BIND_KEYS], "Y + A"));
    CHECK(!strcmp(soul()->cells[0], "Q + E") && !strcmp(soul()->cells[1], "-"));
    DOWN(NORTH), DOWN(SOUTH), SEES(X | A), UP(NORTH), UP(SOUTH);
    DOWN(LEFT_SHOULDER), DOWN(RIGHT_SHOULDER), SEES(L | R), UP(LEFT_SHOULDER), UP(RIGHT_SHOULDER);

    /* LB, then RB, let go: a combo. The press that opened the row, let go only now, doesn't end it */
    wait_for_pad();
    bindings_capture_button_up(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK(bindings_capturing());
    CHECK(bindings_capture_button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) && bindings_capturing());
    CHECK(bindings_capture_button(SDL_GAMEPAD_BUTTON_BACK) && bindings_capturing());  /* the overlay's: not taken */
    CHECK(bindings_capture_button(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) && bindings_capturing());
    bindings_capture_button_up(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(!bindings_capturing() && !strcmp(soul()->cells[BIND_KEYS], "LB + RB"));

    /* in a fight: LB alone is L; both are X + A and nothing else, until each is let go */
    DOWN(LEFT_SHOULDER), SEES(L), DOWN(RIGHT_SHOULDER), SEES(X | A), SEES(X | A);
    UP(LEFT_SHOULDER), SEES(0), DOWN(LEFT_SHOULDER), SEES(X | A), UP(RIGHT_SHOULDER), SEES(0);
    UP(LEFT_SHOULDER), SEES(0), DOWN(LEFT_SHOULDER), SEES(L), UP(LEFT_SHOULDER);
    /* in place of X + A on the controller; A and X on their own as always; the keyboard keeps its own */
    DOWN(NORTH), SEES(X), DOWN(SOUTH), SEES(X), UP(NORTH), SEES(A), UP(SOUTH), SEES(0);
    keys[SDL_SCANCODE_Q] = keys[SDL_SCANCODE_RETURN] = true, SEES(X | A), keys[SDL_SCANCODE_Q] = keys[SDL_SCANCODE_RETURN] = false;
    /* out of the fight they are L and R, and X + A is X + A; let go after a fight ends, they press nothing first */
    DOWN(LEFT_SHOULDER), DOWN(RIGHT_SHOULDER), SEES(X | A), stage_state = BATTLE_RESULT, SEES(0);
    UP(LEFT_SHOULDER), UP(RIGHT_SHOULDER), SEES(0), DOWN(LEFT_SHOULDER), DOWN(RIGHT_SHOULDER), SEES(L | R);
    UP(LEFT_SHOULDER), UP(RIGHT_SHOULDER), DOWN(NORTH), DOWN(SOUTH), SEES(X | A), UP(NORTH), UP(SOUTH), SEES(0);
    battle_state = 0, DOWN(LEFT_SHOULDER), DOWN(RIGHT_SHOULDER), SEES(L | R), UP(LEFT_SHOULDER), UP(RIGHT_SHOULDER);
    battle_state = 1, stage_state = BATTLE_MAIN, SEES(0);

    /* saved and read back; COPY THE EXPLORING KEYS leaves it alone; cleared, X + A is back */
    FILE *f = tmpfile();
    bindings_save(f), rewind(f);
    char line[256];
    int seen = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        seen += !strcmp(line, "BATTLE_PAD_SOULTIMATE=L SHOULDER + R SHOULDER") || !strcmp(line, "PAD_SOULTIMATE=-");
    }
    CHECK(seen == 2);
    pick(SOUL_ROW, BIND_KEYS), bindings_action(SETTINGS_CLEAR);
    CHECK(!strcmp(soul()->cells[BIND_KEYS], "Y + A") && sets[SET_BATTLE][IN_SOUL].pad == PAD_NONE);  /* cleared: the default again */
    DOWN(NORTH), DOWN(SOUTH), SEES(X | A), UP(NORTH), UP(SOUTH);
    CHECK(bindings_load_line("BATTLE_PAD_SOULTIMATE", "L SHOULDER + R SHOULDER") && !strcmp(soul()->cells[BIND_KEYS], "LB + RB"));
    pick(RESET_ROW, 0), bindings_action(SETTINGS_ACCEPT);
    CHECK(!strcmp(soul()->cells[BIND_KEYS], "LB + RB"));
    CHECK(bindings_load_line("BATTLE_PAD_SOULTIMATE", "L SHOULDER + nonsense") && !strcmp(soul()->cells[BIND_KEYS], "X + A"));  /* X's exploring button now */

    /* three, a trigger and stick presses among them; one button alone; a fourth isn't taken */
    wait_for_pad();
    CHECK(!bindings_capture_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 30000) && bindings_capturing());
    bindings_capture_button(SDL_GAMEPAD_BUTTON_LEFT_STICK), bindings_capture_button(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    bindings_capture_button(SDL_GAMEPAD_BUTTON_WEST);
    CHECK(!bindings_capture_axis(SDL_GAMEPAD_AXIS_LEFTX, 30000) && bindings_capturing());
    CHECK(!bindings_capture_axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0) && !bindings_capturing() && !strcmp(soul()->cells[BIND_KEYS], "LT + L3 + R3"));
    pad_axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 32767, DOWN(LEFT_STICK), CHECK((game() & (X | A)) == 0);
    DOWN(RIGHT_STICK), SEES(X | A), pad_axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = 0, UP(LEFT_STICK), UP(RIGHT_STICK), SEES(0);
    wait_for_pad();
    bindings_capture_button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), bindings_capture_button_up(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(!strcmp(soul()->cells[BIND_KEYS], "LB") && !soul()->conflict[BIND_KEYS]);
    DOWN(LEFT_SHOULDER), SEES(X | A), UP(LEFT_SHOULDER), SEES(0);

    /* a key, and a mouse button: in a fight, and in place of the keyboard's X + A */
    pick(SOUL_ROW, 0), bindings_pad_only(0), pick(SOUL_ROW, 0), bindings_action(SETTINGS_ACCEPT);
    CHECK(bindings_capture_key(SDL_SCANCODE_G) && !strcmp(soul()->cells[0], "G"));
    bindings_action(SETTINGS_CLEAR), CHECK(!strcmp(soul()->cells[0], "Tab + E"));
    bindings_action(SETTINGS_ACCEPT), CHECK(bindings_capture_key(SDL_SCANCODE_G) && !strcmp(soul()->cells[0], "G"));
    keys[SDL_SCANCODE_G] = true, SEES(X | A), stage_state = BATTLE_MENU, SEES(0), stage_state = BATTLE_MAIN;
    const int x = sets[SET_BATTLE][IN_X].keys[0], a = sets[SET_BATTLE][IN_A].keys[0];
    keys[SDL_SCANCODE_G] = false, keys[x] = keys[a] = true, SEES(X), keys[x] = keys[a] = false;
    bindings_action(SETTINGS_ACCEPT), CHECK(bindings_capture_mouse(SDL_BUTTON_MIDDLE));
    mouse_held = SDL_BUTTON_MMASK, SEES(X | A), mouse_held = 0, SEES(0);
    /* COPY THE EXPLORING KEYS leaves the mouse's part alone too */
    copy_exploring_to_battle(), mouse_held = SDL_BUTTON_MMASK, SEES(X | A), mouse_held = 0, SEES(0);

    /* Blasters' missions, which have no stages: not with their R menu open, whose A can retire */
    stage_state = 0, busters_state = 1, keys[SDL_SCANCODE_G] = true, SEES(X | A), menu_open = 1, SEES(0);
    DOWN(LEFT_SHOULDER), SEES(L), menu_open = 0, SEES(X | A), UP(LEFT_SHOULDER), keys[SDL_SCANCODE_G] = false, SEES(0);

    /* the D-pad by its arrow, so the longest combo fits its cell */
    CHECK(bindings_load_line("BATTLE_PAD_SOULTIMATE", "L TRIGGER + D-PAD UP + R STICK PRESS"));
    CHECK(!strcmp(soul()->cells[BIND_KEYS], "LT + \x01 + R3"));
    return 0;
}
"""
        _run_bindings_driver(self, "soultimate", main_body)

    def test_soultimate_prompt(self) -> None:
        """X + A in the fight's prompt and in help texts shows the Soultimate's own button; other icons don't."""
        main_body = r"""
/* five icon sheets and one list of requests, as the game's (yw4_hook_gaiji_render) */
static uint8_t sheets[5][0x20];
static uint64_t list[5];
static uint8_t reqs[4][0x38];
static void ask(int i, const char *name, int x, int y) {
    uint64_t r = (uint64_t)(uintptr_t)reqs[i];
    st32(r, gaiji_crc(name)), st32(r + 4, (uint32_t)x), st32(r + 8, (uint32_t)y), st32(r + 12, 20), st32(r + 16, 20);
}
static void draw(int first, int n) {
    static CPUState cpu;
    cpu.x[0] = list[0], cpu.x[2] = (uint64_t)(uintptr_t)reqs[first], cpu.x[3] = (uint64_t)n;
    yw4_hook_gaiji_render(&cpu);
}
static void frame(int split) {  /* the HUD's rows: Watch skill (X), the Soultimate (X over A), and A elsewhere */
    if (split) for (int i = 0; i < 4; i++) draw(i, 1);
    else draw(0, 4);
}
static void ask_all(void) {
    ask(0, "gaiji_bt01_s001", 1500, 828), ask(1, "gaiji_bt01_s001", 1448, 941), ask(2, "gaiji_bt02_s001", 1448, 969);
    ask(3, "gaiji_bt02_s000", 1700, 1000);
}
static Box at(int i) { return box_get((uint64_t)(uintptr_t)reqs[i]); }
static void shows(int i, const char *name, int line) {
    const uint32_t got = ld32((uint64_t)(uintptr_t)reqs[i]);
    if (got != gaiji_crc(name)) printf("line %d: icon %d is not %s\n", line, i, name), exit(1);
}
static void check(int ok, const char *what, int line) {
    if (!ok) printf("line %d: %s\n", line, what), exit(1);
}
#define SHOWS(i, name) shows(i, name, __LINE__)
#define CHECK(c) check(c, #c, __LINE__)
static void combo(const char *pad) { sets_ready(), bindings_load_line("BATTLE_PAD_SOULTIMATE", pad); }

int main(void) {
    uint8_t *memory = calloc(1, 0x5866000);  /* the game's main module, up to its list of sheets */
    main_base = (uint64_t)(uintptr_t)memory;
    for (int i = 0; i < 5; i++) list[i] = (uint64_t)(uintptr_t)sheets[i];
    st64(main_base + 0x58654f8, (uint64_t)(uintptr_t)list), st32(main_base + 0x5865500, 5);
    battle_state = 1, stage_state = BATTLE_MAIN;
    FLAG_SET(using_pad, 1), FLAG_SET(pad_style, STYLE_XBOX);

    gaiji_init();  /* every Switch icon name is found by its CRC, and nothing else is */
    for (int i = 0; i < n_nx_names; i++) CHECK(nx_names[nx_find(nx_names[i].crc)].crc == nx_names[i].crc);
    CHECK(nx_find(0) < 0 && nx_find(gaiji_crc("gaiji_g")) < 0);

    /* nothing set: X (battles' own place for it, the top button) and A */
    ask_all(), frame(0);
    SHOWS(0, "gaiji_bt01"), SHOWS(1, "gaiji_bt01"), SHOWS(2, "gaiji_bt03"), SHOWS(3, "gaiji_bt03");
    const Box plain = at(1), plain_a = at(2);

    /* two buttons: one in each place, as large as any; the other X and A stay; again when the game asks nothing new,
     * and when each icon comes in a call of its own */
    combo("L SHOULDER + R TRIGGER");
    for (int k = 0; k < 3; k++) {
        if (k == 2) ask_all(), frame(1);  /* A is known from here on */
        frame(k == 2);
        SHOWS(0, "gaiji_bt01"), SHOWS(1, "gaiji_bt05"), SHOWS(2, "gaiji_bt08"), SHOWS(3, "gaiji_bt03");
        Box x = at(1), a = at(2);
        CHECK(!memcmp(&x, &plain, sizeof x) && !memcmp(&a, &plain_a, sizeof a));
    }

    /* one: in the middle, over the "+", and nothing in A's place; cleared, X + A is back where it was */
    combo("L SHOULDER"), frame(0);
    SHOWS(1, "gaiji_bt05"), SHOWS(3, "gaiji_bt03");
    CHECK(at(1).y == 955 && at(1).x == plain.x && at(1).w == plain.w && !at(2).w && !at(2).h);
    combo("-"), frame(0);
    Box x = at(1), a = at(2);
    SHOWS(1, "gaiji_bt01"), SHOWS(2, "gaiji_bt03"), CHECK(!memcmp(&x, &plain, sizeof x) && !memcmp(&a, &plain_a, sizeof a));

    /* three: the last two take turns */
    combo("L SHOULDER + R SHOULDER + D-PAD UP");
    int second = 0, third = 0;
    for (int k = 0; k < 25; k++, SDL_Delay(100)) {
        frame(0), SHOWS(1, "gaiji_bt05");
        const uint32_t got = ld32((uint64_t)(uintptr_t)reqs[2]);
        second += got == gaiji_crc("gaiji_bt07"), third += got == gaiji_crc("gaiji_key_up");
    }
    CHECK(second && third && second + third == 25);

    /* a Switch controller: its own sheet, in the style the game asked for where it has it */
    FLAG_SET(pad_style, STYLE_NINTENDO), combo("L SHOULDER + R TRIGGER"), ask_all(), frame(0);
    SHOWS(1, "gaiji_bt05_s001"), SHOWS(2, "gaiji_bt08_s001");
    /* one under the other, only in battles */
    battle_state = 0, ask_all(), frame(0), SHOWS(1, "gaiji_bt01_s001"), SHOWS(2, "gaiji_bt02_s001");

    /* in a line of a help text, in battles or not: "X+A", "X + A" (1.5 icons between), but not a bar's "X Pin   A"
     * (2.1), nor an A on the next line or before the X */
    static const struct { int ax, ay, pair; } line[] = {
        {1012 + 20 + 11, 500, 1}, {1012 + 20 + 30, 500, 1}, {1012 + 20 + 42, 500, 0}, {1062, 530, 0}, {970, 500, 0}};
    for (int b = 0; b < 2; b++)
        for (size_t k = 0; k < sizeof line / sizeof *line; k++) {
            battle_state = b, SDL_Delay(120);  /* the icons of the text before are forgotten */
            ask(0, "gaiji_bt01_s000", 1012, 500), ask(1, "gaiji_bt02_s000", line[k].ax, line[k].ay), draw(0, 2);
            SHOWS(0, line[k].pair ? "gaiji_bt05_s000" : "gaiji_bt01_s000");
            SHOWS(1, line[k].pair ? "gaiji_bt08_s000" : "gaiji_bt02_s000");
        }
    combo("L SHOULDER"), ask(1, "gaiji_bt02_s000", 1062, 500), draw(0, 2);
    SHOWS(0, "gaiji_bt05_s000"), CHECK(at(0).x == 1037 && at(0).w == 20 && !at(1).w);  /* over the "+" */
    combo("L SHOULDER + R TRIGGER"), SDL_Delay(120);

    /* the keyboard: its own X + A while only the controller has one; then the key, in the middle */
    FLAG_SET(using_pad, 0), ask_all(), frame(0), CHECK(at(2).w > 0 && at(1).y == 941);
    bindings_load_line("BATTLE_KEY1_SOULTIMATE", "G"), frame(0);
    SHOWS(1, "gaiji_g"), CHECK(at(1).y == 955 && !at(2).w);
    free(memory);
    return 0;
}
"""
        _run_bindings_driver(self, "soultimate_prompt", main_body)

    def test_every_binding_survives_a_restart(self):
        """Each key and each button of a controller, bound, saved, and read back as at the next start (issue #50)."""
        main_body = r"""
static void restart(char *out, size_t n) {  /* what bindings_save writes, read by a game that has just started */
    static FILE *f;
    if (!f) f = tmpfile();
    rewind(f), bindings_save(f);
    size_t wrote = (size_t)ftell(f);
    rewind(f);
    if (wrote >= n || fread(out, 1, wrote, f) != wrote) exit(90);
    out[wrote] = 0;
    reset();
    battle_set_known = battle_from_file = keys_version = file_keys = file_run = hints_migrated = 0;
    char line[256];
    for (const char *p = out; *p; p += strcspn(p, "\n") + 1) {
        snprintf(line, sizeof line, "%.*s", (int)strcspn(p, "\n"), p);
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0, bindings_load_line(line, eq + 1);
    }
    sets_ready();
}
static char text[16384];
static int keys_back(int set, int i, int k, int sc) {
    sets[set][i].keys[k] = sc;
    restart(text, sizeof text);
    if (sets[set][i].keys[k] == sc) return 1;
    printf("set %d %s key %d: scancode %d (%s) came back as %d\n", set, inputs[i].id, k + 1, sc, key_name(sc), sets[set][i].keys[k]);
    return 0;
}
static int pad_back(int set, int i, int pad) {
    sets[set][i].pad = pad;
    restart(text, sizeof text);
    if (sets[set][i].pad == pad) return 1;
    printf("set %d %s: pad %d (%s) came back as %d\n", set, inputs[i].id, pad, pad_name(pad), sets[set][i].pad);
    return 0;
}
int main(void) {
    int bad = 0;
    sets_ready();
    for (int set = 0; set < NSETS; set++)
        for (int i = 0; i < NINPUTS; i++) {
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++) bad += !pad_back(set, i, b);
            for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT * 2; a++)
                if (a / 2 < SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a & 1) bad += !pad_back(set, i, AXIS(a / 2, a & 1));
            for (int b = 0; b < 4; b++) bad += !pad_back(set, i, PAD_FACE + b);
            bad += !pad_back(set, i, PAD_NONE);
            for (int k = 0; k < BIND_KEYS; k++) bad += !keys_back(set, i, k, SDL_SCANCODE_MINUS) + !keys_back(set, i, k, 0);
        }
    for (int k = 0; k < BIND_KEYS; k++)
        for (int sc = 1; sc < SDL_SCANCODE_COUNT; sc++) bad += !keys_back(SET_FIELD, IN_X, k, sc) + !keys_back(SET_BATTLE, IN_RS_UP, k, sc);
    for (int set = 0; set < NSETS; set++)
        for (int p = 0; p < BMOUSE_PARTS; p++)
            for (int i = -1; i < NINPUTS; i++) {
                mouse_map[set][p] = i;
                restart(text, sizeof text);
                if (mouse_map[set][p] != i) printf("mouse %d %s\n", set, mouse_save[p]), bad++;
            }
    printf("%d lost\n", bad);
    return bad != 0;
}
"""
        _run_bindings_driver(self, "restart", main_body)


class BattleScrollTest(unittest.TestCase):
    """Mouse scroll in battle selects character (D-pad up/down) by default."""

    def test_battle_wheel_bindings(self):
        main_body = r"""
int main(void) {
    uint64_t b = 0;
    int32_t s[4] = {0};

    /* 1. Exploring: wheel up/down does NOT press D-pad up (bit 13) or down (bit 15) */
    battle_state = 0;
    bindings_read(NULL, 0, 1, 0, NULL, &b, s);
    if (b & (1ull << 13)) return 1;
    b = 0;
    bindings_read(NULL, 0, 0, 1, NULL, &b, s);
    if (b & (1ull << 15)) return 2;

    /* 2. In battle: wheel up presses D-pad up (bit 13) */
    battle_state = 1;
    b = 0;
    bindings_read(NULL, 0, 1, 0, NULL, &b, s);
    if (!(b & (1ull << 13))) return 3;
    if (b & (1ull << 15)) return 4;

    /* 3. In battle: wheel down presses D-pad down (bit 15) */
    b = 0;
    bindings_read(NULL, 0, 0, 1, NULL, &b, s);
    if (!(b & (1ull << 15))) return 5;
    if (b & (1ull << 13)) return 6;

    /* 4. Upgrade older settings lines where KEY2 was '-' */
    bindings_load_line("BATTLE_KEY1_DPAD_UP", "Up");
    bindings_load_line("BATTLE_KEY2_DPAD_UP", "-");
    bindings_load_line("BATTLE_KEY1_DPAD_DOWN", "Down");
    bindings_load_line("BATTLE_KEY2_DPAD_DOWN", "-");

    b = 0;
    bindings_read(NULL, 0, 1, 0, NULL, &b, s);
    if (!(b & (1ull << 13))) return 7;

    b = 0;
    bindings_read(NULL, 0, 0, 1, NULL, &b, s);
    if (!(b & (1ull << 15))) return 8;

    /* 5. Both Arrow Keys and D-pad remain fully active default options */
    bool kbd[SDL_SCANCODE_COUNT] = {0};
    battle_state = 1;
    kbd[SDL_SCANCODE_UP] = true;
    b = 0;
    bindings_read(kbd, 0, 0, 0, NULL, &b, s);
    if (!(b & (1ull << 13))) return 9;
    kbd[SDL_SCANCODE_UP] = false;

    kbd[SDL_SCANCODE_DOWN] = true;
    b = 0;
    bindings_read(kbd, 0, 0, 0, NULL, &b, s);
    if (!(b & (1ull << 15))) return 10;
    kbd[SDL_SCANCODE_DOWN] = false;

    battle_state = 0;
    kbd[SDL_SCANCODE_UP] = true;
    b = 0;
    bindings_read(kbd, 0, 0, 0, NULL, &b, s);
    if (!(b & (1ull << 13))) return 11;
    kbd[SDL_SCANCODE_UP] = false;

    kbd[SDL_SCANCODE_DOWN] = true;
    b = 0;
    bindings_read(kbd, 0, 0, 0, NULL, &b, s);
    if (!(b & (1ull << 15))) return 12;
    kbd[SDL_SCANCODE_DOWN] = false;

    return 0;
}
"""
        _run_bindings_driver(self, "battle_scroll", main_body)


class CxxHeadersTest(unittest.TestCase):
    """The runtime's headers compile as C++ (issue #12): gpu_dlssg.cpp includes some, and g++ stopped on C11's
    `_Noreturn` there. Every header with a function that never returns or a thread-local, with each C++ compiler at
    hand: g++ as it is, clang++ with C11 keywords made errors (it takes them as extensions otherwise)."""

    HEADERS = ("host.h", "kernel.h", "hle.h", "nvn.h", "gpu_internal.h")

    def compilers(self) -> list[tuple[str, list[str]]]:
        cc = check.host_cc()
        name = Path(cc).name
        found = []
        for c, cxx in (("clang", "clang++"), ("gcc", "g++")):
            if name.startswith(c):
                sibling = str(Path(cc).with_name(name.replace(c, cxx, 1))) if os.sep in cc or "/" in cc else name.replace(c, cxx, 1)
                if shutil.which(sibling):
                    found.append(sibling)
        if shutil.which("g++") and "g++" not in found:
            found.append("g++")
        return [(c, ["-Werror=c11-extensions"] if "clang" in Path(c).name else []) for c in found]

    def test_headers_as_cxx(self):
        compilers = self.compilers()
        if not compilers:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as t:
            src = Path(t) / "headers.cpp"
            src.write_text("".join(f'#include "{h}"\n' for h in self.HEADERS) + "int main() { return 0; }\n")
            for cxx, flags in compilers:
                with self.subTest(compiler=cxx):
                    r = subprocess.run([cxx, "-std=c++17", "-fsyntax-only", *flags, f"-I{RUNTIME / 'src'}",
                                        f"-I{RUNTIME / 'include'}",
                                        f"-I{check.REPO / 'third_party' / 'vulkan' / 'include'}", str(src)],
                                       capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, r.stderr[-2000:])
