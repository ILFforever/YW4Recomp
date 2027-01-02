"""`yw4 --cheats` (runtime/src/cheats.c cheats_print), which the launcher builds its Manage cheats page from: every cheat
of the game's own Cheats page is in it with the same values, and the launcher can read each line."""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def strings(c: str) -> str:
    return "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', c)).replace("\\t", "\t").replace("\\n", "\n")


class CheatsListTest(unittest.TestCase):
    def test_same_as_the_games_page(self):
        src = (ROOT / "runtime/src/cheats.c").read_text(encoding="utf-8")
        body = src[src.index("fputs(", src.index("void cheats_print(FILE *out) {")):]
        rows = [line.split("\t") for line in strings(body[:body.index("out);")]).splitlines()]
        listed = {}
        for r in rows:
            self.assertEqual(r[0], "cheat")
            self.assertRegex(r[1], r"^YW4_CHEAT_[A-Z0-9_]+$")
            self.assertTrue(r[2] and r[3] and r[4] and len(r) >= 7, r)
            for v in r[5:]:
                self.assertRegex(v, r"^[a-z0-9]+=[^=]+$")
            listed[r[1]] = (r[2], [v.split("=")[0] for v in r[5:]])
        settings = (ROOT / "runtime/src/settings.c").read_text(encoding="utf-8")
        page = settings[settings.index("static const Setting cheats[] = {"):]
        page = page[:page.index("\n};")]
        own = dict((k, re.findall(r'"([^"]*)"', v)) for k, v in re.findall(r'"(YW4_CHEAT_\w+)",\s*\{([^}]*)\}', page))
        self.assertGreaterEqual(len(own), 3)
        self.assertEqual({k: v for k, (live, v) in listed.items() if live == "Toggleable in game"}, own)


if __name__ == "__main__":
    unittest.main()
