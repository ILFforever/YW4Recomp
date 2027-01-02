"""`yw4 --cheats` (runtime/src/cheats.c cheats_print), which the launcher builds its Manage cheats page from: every cheat
of the game's own Cheats page is in it with the same values, and it is JSON the launcher reads."""

from __future__ import annotations

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class CheatsListTest(unittest.TestCase):
    def test_same_as_the_games_page(self):
        src = (ROOT / "runtime/src/cheats.c").read_text(encoding="utf-8")
        body = src[src.index("fputs(", src.index("void cheats_print(FILE *out) {")):]
        literals = re.findall(r'"((?:[^"\\]|\\.)*)"', body[:body.index("out);")])
        said = json.loads("".join(json.loads(f'"{s}"') for s in literals))
        self.assertEqual(said["format"], 1)  # every launcher since 1.9.0 reads it: see cheats_print before changing it
        listed = {}
        for box in said["boxes"]:
            self.assertTrue(box["title"] and box["cheats"])
            for c in box["cheats"]:
                self.assertRegex(c["key"], r"^YW4_CHEAT_[A-Z0-9_]+$")
                self.assertTrue(c["name"] and c["text"] and len(c["values"]) >= 2)
                for value, name in c["values"]:
                    self.assertRegex(value, r"^[A-Za-z0-9._-]+$")
                    self.assertTrue(name)
                listed[c["key"]] = (box["title"], [v for v, _ in c["values"]])
        settings = (ROOT / "runtime/src/settings.c").read_text(encoding="utf-8")
        page = settings[settings.index("static const Setting cheats[] = {"):]
        page = page[:page.index("\n};")]
        own = dict((k, re.findall(r'"([^"]*)"', v)) for k, v in re.findall(r'"(YW4_CHEAT_\w+)",\s*\{([^}]*)\}', page))
        self.assertGreaterEqual(len(own), 3)
        self.assertEqual({k: v for k, (title, v) in listed.items() if title == "Toggleable in game"}, own)


if __name__ == "__main__":
    unittest.main()
