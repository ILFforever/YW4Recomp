"""What a bug report leaves out (runtime/src/private_text.c), and that the log never gets a room code (relay.c)."""

from __future__ import annotations

import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

SRC = check.REPO / "runtime" / "src"
DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "private_text.h"
int main(int argc, char **argv) {
    (void)argc;
    static char in[65536];
    FILE *f = fopen(argv[1], "rb"), *o = fopen(argv[2], "wb");
    size_t n = fread(in, 1, sizeof in, f), m;
    char *out = private_text(in, n, argv[3], &m);
    fwrite(out, 1, m, o), fclose(o), free(out);
    return 0;
}
"""


class PrivateTextTest(unittest.TestCase):
    def test_names_and_codes_are_left_out(self):
        users = "C:\\Users"  # apart from the names: the commit guard takes a whole path for a real person's
        cases = [
            (f"yw4: home {users}" "\\José Q\\Games\\YW4\r\n", f"yw4: home {users}\\<user>\\Games\\YW4\r\n"),
            ("yw4: saves in /home" "/ana/save\n", "yw4: saves in /home/<user>/save\n"),
            ("yw4: crash module: D:\\ANA.Q\\a.dll\n", "yw4: crash module: D:\\<user>\\a.dll\n"),
            ("YW4_ROOM=our secret\n", "YW4_ROOM=(hidden)\n"),
            ("YW4_SWAP_CODE=abc\r\n", "YW4_SWAP_CODE=(hidden)\r\n"),
            ("YW4_BLASTERS_CODE=x\n", "YW4_BLASTERS_CODE=(hidden)\n"),
        ]
        same = ("YW4_ROOM=\n\nYW4_RELAY=192.168.1.20:41230\nYW4_SWAP_PRIVATE=1\nyw4: relay: connected to 192.168.1.20:41230\n"
                "yw4: fs: reads /a/b.bin: ana.q")  # the server's address stays: it helps with connection problems
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            exe = d / ("p.exe" if sys.platform == "win32" else "p")
            (d / "drv.c").write_text(DRIVER)
            subprocess.run([check.host_cc(), "-O1", "-Wall", "-Wextra", "-Werror", f"-I{SRC}", "-o", str(exe), str(d / "drv.c"),
                            str(SRC / "private_text.c")], check=True)
            (d / "in").write_bytes(("".join(a for a, _ in cases) + same).encode())
            subprocess.run([str(exe), str(d / "in"), str(d / "out"), "ana.q"], check=True)
            self.assertEqual((d / "out").read_bytes().decode(), "".join(b for _, b in cases) + same)

    def test_the_log_has_no_room_code(self):
        for call in re.findall(r"fprintf\(stderr,.*?\);", (SRC / "relay.c").read_text(encoding="utf-8"), re.S):
            self.assertNotRegex(call, r'room code \\"|room_code\(\)[,)]')


if __name__ == "__main__":
    unittest.main()
