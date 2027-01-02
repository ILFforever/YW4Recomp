"""runtime/src/bc7.c packs the Ark Book's pages: read back with the other decoder there is (tools/yw4/bc7.py)."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check
from tools.yw4 import bc7

RUNTIME = check.REPO / "runtime"
W, H = 24, 20

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "bc7.h"
int main(int argc, char **argv) {
    enum { W = 24, H = 20 };
    static unsigned char px[W * H * 4];
    FILE *f = fopen(argv[1], "rb");
    if (argc < 3 || !f || fread(px, 1, sizeof px, f) != sizeof px) return 1;
    fclose(f);
    Bc7Picture p = bc7_picture(px, W, H);
    f = fopen(argv[2], "wb");
    if (!p.data || !f) return 1;
    fwrite(p.data, 1, bc7_picture_size(p.w, p.h, p.levels), f);
    printf("%u %zu\n", p.levels, bc7_picture_size(p.w, p.h, p.levels));
    return fclose(f);
}
"""


def picture() -> bytes:
    """Blocks of one colour, a slope, two colours, a see-through edge, each in its own columns."""
    out = bytearray()
    for y in range(H):
        for x in range(W):
            if x < 8:
                out += bytes((247, 238, 218, 255))
            elif x < 12:
                out += bytes((100 + 5 * (x - 8) + 2 * (y & 3), 90 + 5 * (x - 8) + 2 * (y & 3), 80, 255))
            elif x < 20:
                out += bytes((56, 20, 24, 255) if (x + y) % 3 else (247, 238, 218, 255))
            else:
                a = (x - 20) * 85
                out += bytes((a, a, a, a))
    return bytes(out)


class Bc7Pack(unittest.TestCase):
    def test_reads_back(self):
        cc = check.host_cc()
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "t.c").write_text(DRIVER)
            (d / "in").write_bytes(picture())
            exe = d / ("t.exe" if sys.platform == "win32" else "t")
            subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Werror", f"-I{RUNTIME / 'src'}", str(d / "t.c"),
                            str(RUNTIME / "src" / "bc7.c"), "-o", str(exe), *([] if sys.platform == "win32" else ["-lm"])], check=True)
            said = subprocess.run([str(exe), str(d / "in"), str(d / "out")], check=True, capture_output=True, text=True).stdout
            data = (d / "out").read_bytes()
        self.assertEqual(said.split(), ["5", str(len(data))])
        want = picture()
        for by in range(H // 4):
            for bx in range(W // 4):
                at = (by * (W // 4) + bx) * 16
                for i, got in enumerate(bc7.decode_block(data[at:at + 16])):
                    p = ((by * 4 + i // 4) * W + bx * 4 + i % 4) * 4
                    most = 0 if bx < 2 else 3  # one colour: exact
                    self.assertLessEqual(max(abs(a - b) for a, b in zip(got, want[p:p + 4])), most, (bx, by, i, got, want[p:p + 4]))
                    if bx < 5:
                        self.assertEqual(got[3], 255)


if __name__ == "__main__":
    unittest.main()
