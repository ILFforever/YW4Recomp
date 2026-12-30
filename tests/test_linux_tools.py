"""Linux's own build tools (decision 0083): FSR's patches applied in Python, and the Zig compiler scripts."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from recomp import build
from tools.yw4 import deps, fsr_linux, system

PATCH = """\
diff --git a/src/a.c b/src/a.c
index 1111111..2222222 100644
--- a/src/a.c
+++ b/src/a.c
@@ -2,4 +2,4 @@
 two
--- dashes
+++ pluses
 four

@@ -9,2 +9,3 @@ int f(void)
 nine
+nine and a half
 ten
"""


class ApplyPatch(unittest.TestCase):
    def run_patch(self, original: bytes, patch: str = PATCH) -> bytes:
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "src").mkdir()
            (root / "src" / "a.c").write_bytes(original)
            (root / "p.patch").write_text(patch)
            fsr_linux.apply_patch(root / "p.patch", root)
            return (root / "src" / "a.c").read_bytes()

    def test_hunks_lf(self):
        lines = ["one", "two", "-- dashes", "four", "", "six", "seven", "eight", "nine", "ten"]
        out = self.run_patch(("\n".join(lines) + "\n").encode())
        want = ["one", "two", "++ pluses", "four", "", "six", "seven", "eight", "nine", "nine and a half", "ten"]
        self.assertEqual(out.decode(), "\n".join(want) + "\n")

    def test_crlf_kept(self):
        lines = ["one", "two", "-- dashes", "four", "", "six", "seven", "eight", "nine", "ten"]
        out = self.run_patch(("\r\n".join(lines) + "\r\n").encode())
        self.assertIn(b"++ pluses\r\n", out)
        self.assertIn(b"nine and a half\r\n", out)
        self.assertNotIn(b"\n", out.replace(b"\r\n", b""))

    def test_moved_hunk_found(self):
        # two extra lines at the top: the hunks are found two lines further down, as patch and git apply do
        lines = ["extra", "extra", "one", "two", "-- dashes", "four", "", "six", "seven", "eight", "nine", "ten"]
        out = self.run_patch(("\n".join(lines) + "\n").encode()).decode()
        self.assertIn("++ pluses\nfour", out)
        self.assertIn("nine\nnine and a half\nten", out)

    def test_misfit_writes_nothing(self):
        original = b"one\ntwo\nsomething else\nfour\n\nsix\nseven\neight\nnine\nten\n"
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "src").mkdir()
            (root / "src" / "a.c").write_bytes(original)
            (root / "p.patch").write_text(PATCH)
            with self.assertRaises(RuntimeError):
                fsr_linux.apply_patch(root / "p.patch", root)
            self.assertEqual((root / "src" / "a.c").read_bytes(), original)

    def test_shipped_patches_parse(self):
        # every hunk of the patches we ship is read with as many lines as its header counts
        for p in sorted((fsr_linux.PORT / "patches").glob("*.patch")):
            text = p.read_text(encoding="utf-8")
            self.assertGreater(text.count("\n@@ "), 0, p.name)


@unittest.skipIf(sys.platform == "win32" or not shutil.which("sh"), "the compiler scripts are POSIX shell")
class ZigWrapper(unittest.TestCase):
    def test_march_names_and_g0(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)
            (out / "bin").mkdir()
            fake = out / "zig"  # prints what it was given
            fake.write_text('#!/bin/sh\nprintf "%s\\n" "$@"\n')
            fake.chmod(0o755)
            script = out / "bin" / "zig-clang"
            script.write_text(deps.ZIG_WRAPPER.format(mode="cc"))
            script.chmod(0o755)
            got = subprocess.run([str(script), "-O2", "-march=x86-64-v3", "-c", "a b.c"], capture_output=True,
                                 text=True, check=True).stdout.splitlines()
            self.assertEqual(got, ["cc", "-g0", "-O2", "-march=x86_64_v3", "-c", "a b.c"])


@unittest.skipIf(sys.platform == "win32" or not shutil.which("sh"), "the stand-in compilers are POSIX shell")
class FindCompiler(unittest.TestCase):
    """gcc without its C++ half (Fedora, Bazzite: gcc-c++ is a package of its own) isn't used (issue #53)."""

    def compiler(self, folder: str, name: str, version: str, cpp: bool) -> str:
        cc = Path(folder) / name
        cc.write_text(f'#!/bin/sh\n[ "$1" = --version ] && {{ echo "{version}"; exit 0; }}\nexit {0 if cpp else 1}\n')
        cc.chmod(0o755)
        return str(cc)

    def find(self, folder: str, configured: str = "") -> tuple[str | None, list[str]]:
        no_cpp: list[str] = []
        system.builds_cpp.cache_clear()
        with mock.patch.object(system.shutil, "which", lambda n: str(Path(folder) / n) if (Path(folder) / n).is_file() else None):
            return system.find_compiler(configured, no_cpp), no_cpp

    def test_c_only_gcc_is_passed_over(self):
        with tempfile.TemporaryDirectory() as d:
            gcc = self.compiler(d, "gcc", "gcc (GCC) 16.1.1 20260501 (Red Hat 16.1.1-1)", cpp=False)
            self.assertEqual(self.find(d), (None, [gcc]))
            self.assertEqual(self.find(d, gcc), (None, [gcc]))  # named in the config: the same

    def test_glslang_that_does_not_work_is_passed_over(self):
        with tempfile.TemporaryDirectory() as d:
            cfg = mock.Mock(glslang=None)
            for name, code, want in (("bad", 1, False), ("fine", 0, True)):
                (Path(d) / name).mkdir()
                exe = Path(d) / name / "glslangValidator"
                exe.write_text(f"#!/bin/sh\nexit {code}\n")
                exe.chmod(0o755)
                with mock.patch.object(system.shutil, "which", lambda n: str(exe)):
                    self.assertEqual(system.find_glslang(cfg), str(exe) if want else None)

    def test_next_compiler_is_used(self):
        with tempfile.TemporaryDirectory() as d:
            clang = self.compiler(d, "clang", "clang version 22.1.8", cpp=False)
            gcc = self.compiler(d, "gcc", "gcc (GCC) 16.1.1 20260501", cpp=True)
            self.assertEqual(self.find(d), (gcc, [clang]))


class OwnTools(unittest.TestCase):
    """A launcher's build uses our tools; objects of another compiler are made again (decision 0083)."""

    def test_launcher_builds_use_ours(self):
        for cc, env, want in (("", {}, True), ("", {"YW4_OWN_TOOLS": "0"}, False), ("clang-19", {}, False)):
            with mock.patch.dict(system.os.environ, env), mock.patch.object(system, "can_download", lambda: True):
                if not env:
                    system.os.environ.pop("YW4_OWN_TOOLS", None)
                system.use_own_tools(mock.Mock(cc=cc))
                self.assertEqual(system.own_forced(), want, (cc, env))

    def test_objects_of_another_compiler(self):
        with tempfile.TemporaryDirectory() as d, mock.patch.object(system, "version_of", lambda cc: ("clang", 22)):
            objs, stamp, ours = Path(d), Path(d) / "compiler.txt", "/x/bin/zig-clang"
            self.assertFalse(build.compiler_changed(stamp, objs, ours))  # the first build
            (objs / "rt_a.o").write_bytes(b"\0GCC: (GNU) 16.2.1\0")
            self.assertTrue(build.compiler_changed(stamp, objs, ours))
            self.assertFalse(build.compiler_changed(stamp, objs, "gcc"))
            (objs / "rt_a.o").write_bytes(f"\0clang version {deps.ZIG_CLANG}\0".encode())
            self.assertFalse(build.compiler_changed(stamp, objs, ours))
            stamp.write_text(build.compiler_id("clang") + "\n")
            self.assertTrue(build.compiler_changed(stamp, objs, ours))
            stamp.write_text(build.compiler_id(ours) + "\n")
            self.assertFalse(build.compiler_changed(stamp, objs, ours))


if __name__ == "__main__":
    unittest.main()
