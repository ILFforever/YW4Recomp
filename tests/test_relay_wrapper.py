"""Runs tools/relay/test_relay.py against both relays: relay.py, and relay.c, which is what the servers run (Linux only)."""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from recomp import check

SCRIPT = Path(__file__).resolve().parent.parent / "tools" / "relay" / "test_relay.py"


class RelayScriptTest(unittest.TestCase):
    def run_script(self, **env):
        try:
            r = subprocess.run([sys.executable, str(SCRIPT)], capture_output=True, text=True, timeout=120,
                               env={**os.environ, **env})
        except subprocess.TimeoutExpired:
            self.fail("test_relay.py timed out after 120 s")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("all relay tests passed", r.stdout)

    def test_python_relay(self):
        self.run_script(YW4_RELAY_CMD="")

    @unittest.skipUnless(sys.platform == "linux", "relay.c is for Linux servers")
    def test_c_relay(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "yw4-relay"
            subprocess.run([check.host_cc(), "-O2", "-Wall", "-Werror", "-o", str(exe), str(SCRIPT.with_name("relay.c"))], check=True)
            self.run_script(YW4_RELAY_CMD=str(exe))


if __name__ == "__main__":
    unittest.main()
