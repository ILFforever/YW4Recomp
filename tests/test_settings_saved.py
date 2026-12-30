"""runtime/src/settings.c: every setting written to settings.ini is read back at the next start (issue #50)."""

from __future__ import annotations

import re
import unittest
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "runtime" / "src" / "settings.c").read_text(encoding="utf-8")


def body(name: str) -> str:
    m = re.search(r"^(?:static )?void " + name + r"\([^;{]*\) \{\n(.*?)^\}", SRC, re.S | re.M)
    assert m, name
    return m.group(1)


class SettingsSavedTest(unittest.TestCase):
    def test_what_is_written_by_name_is_read_by_name(self):
        written = set(re.findall(r"(YW4_[A-Z_0-9]+)=%", body("write_settings")))
        self.assertIn("YW4_HUD_PARTS", written)  # the pattern still finds them
        read = set(re.findall(r'"(YW4_[A-Z_0-9]+)"', body("settings_load")))
        rows = set(re.findall(r'"(YW4_[A-Z_0-9]+)",\s*\{', SRC))  # the panel's rows: settings_load goes through all of them
        self.assertEqual(written - read - rows, set())


if __name__ == "__main__":
    unittest.main()
