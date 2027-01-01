"""Every setting, changed in the running game and compared after a restart.

    python -m tools.dev.settings_check [--chains 2]

Starts the built game again and again on settings files of its own (the owner's is never touched). Each start checks that
everything the last run left is back, then moves every setting to its next value the way the settings page does
(the control file, docs/debugging.md), lets the game save, and ends it. The rounds cover every option of every row; what isn't a
row (the performance HUD, theme, keyboard language, mouse, running, vibration, icons) goes through the file the same way.
A few minutes; small windows open meanwhile. Windows only (it resizes the window, which makes the game save).
"""

from __future__ import annotations

import argparse
import concurrent.futures
import ctypes
import os
import re
import subprocess
import sys
import time
from pathlib import Path

from tools.yw4 import config

REPO = Path(__file__).resolve().parents[2]
THEMES = ["recomp", *sorted(p.stem for p in (REPO / "launcher" / "ui" / "themes").glob("*.css"))]
# saved, but not rows of the settings page
OTHERS = {"YW4_HUD": ["1", "2", "0"], "YW4_HUD_CORNER": ["1", "2", "3", "0"], "YW4_HUD_PARTS": ["1", "6", "0", "15"], "YW4_THEME": THEMES,
          "YW4_KEYBOARD": ["hiragana", "katakana", "english"], "YW4_MOUSE_SENS_X": ["0.5", "0.75", "1.0", "1.25", "1.5", "2.0", "3.0"],
          "YW4_MOUSE_SENS_Y": ["3.0", "2.0", "1.5", "1.25", "0.75", "0.5", "1.0"], "YW4_RUMBLE": ["0", "1"], "YW4_SHORTCUT_WHEEL": ["0", "1"],
          "YW4_NINTENDO_LAYOUT": ["1", "0"], "YW4_CONTROLS_ACTIONS": ["0", "1"], "YW4_RUN_MODE": ["1", "2", "3", "4", "0"], "YW4_B_JUMP_ONLY": ["1", "0"],
          "YW4_NICKNAME": ["Dean T", "A=b #1"], "YW4_SWAP_CODE": ["Ark 12", "zz"], "YW4_BLASTERS_CODE": ["Bl-1", "9"],
          "PAD_A": ["EAST", "SOUTH", "MISC 3"], "PAD_Y": ["WEST", "NORTH"], "BATTLE_PAD_Y": ["NORTH", "WEST"], "KEY1_X": ["SCANCODE_45", "F7"]}
# full screen covers the owner's screen: only looked at once, by the file; the card: a change needs that card
BY_FILE = {"YW4_WINDOW", "YW4_GPU"}


def rows() -> dict[str, list[str]]:
    """The settings page's rows and their values, from the table in settings.c; a slider's ends and middle."""
    src = (REPO / "runtime" / "src" / "settings.c").read_text(encoding="utf-8")
    src = src[src.index("static const Setting player[]"):src.index("static const Setting *setting(int i)")]
    out = {}
    for m in re.finditer(r'"(YW4_[A-Z_0-9]+)",\s*\{([^}]*)\}(?:,\s*\w+,\s*\w+_get,\s*\w+,\s*([\d.]+)f,\s*([\d.]+)f)?', src):
        if m[3]:
            lo, hi = float(m[3]), float(m[4])
            out[m[1]] = [f"{v:.2f}" for v in (lo, hi, (lo + hi) / 2)]
        else:
            out[m[1]] = re.findall(r'"([^"]*)"', m[2])
    return {k: v for k, v in out.items() if k not in OTHERS and k not in BY_FILE and len(v) > 1}


def read(path: Path) -> dict[str, str]:
    return dict(ln.split("=", 1) for ln in path.read_text(encoding="utf-8").splitlines() if "=" in ln and ln[0] != "#")


class Game:
    def __init__(self, cfg, folder: Path, ini: Path, size: int):
        self.control, self.size = folder / "control.txt", size
        self.answer = folder / "control.out.txt"
        env = {k: v for k, v in os.environ.items() if not k.startswith("YW4_")}
        env |= {"YW4_SETTINGS_FILE": str(ini), "YW4_CONTROL_FILE": str(self.control), "YW4_AUDIO": "0", "YW4_MOUSE": "0", "YW4_RECORD": "0",
                "YW4_LOG_DIR": str(folder / "logs"), "YW4_PERF_DIR": str(folder / "logs")} | cfg.dlc_env()
        (folder / "save").mkdir(exist_ok=True)
        self.log = open(folder / "run.log", "wb")
        self.p = subprocess.Popen([str(cfg.work_dir / "build" / "yw4.exe"), str(cfg.work_dir / "exefs"), str(cfg.romfs_dir),
                                   str(folder / "save")], env=env, stdout=self.log, stderr=subprocess.STDOUT, cwd=REPO)

    def ask(self, text: str, seconds: int = 60) -> dict[str, str]:
        self.answer.unlink(missing_ok=True)
        tmp = self.control.with_suffix(".tmp")
        tmp.write_text(text + "\nlist\n", encoding="utf-8")
        tmp.replace(self.control)
        end = time.time() + seconds
        while time.time() < end:
            if self.p.poll() is not None:
                raise RuntimeError(f"the game ended (exit code {self.p.returncode}), see {self.log.name}")
            if self.answer.is_file() and not self.control.exists():
                time.sleep(0.3)  # written whole
                return {k: v for k, v in read(self.answer).items() if not v.endswith(" ok")}
            time.sleep(0.1)
        raise RuntimeError(f"no answer from the game, see {self.log.name}")

    def save(self, ini: Path) -> None:
        """Another window size, kept a second: the game saves everything."""
        u, was = ctypes.windll.user32, ini.stat().st_mtime_ns
        found = []

        @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
        def each(h, _):
            pid = ctypes.c_ulong()
            u.GetWindowThreadProcessId(ctypes.c_void_p(h), ctypes.byref(pid))
            if pid.value == self.p.pid and u.IsWindowVisible(ctypes.c_void_p(h)):
                found.append(h)
            return True
        u.EnumWindows(each, None)
        for h in found:
            u.SetWindowPos(ctypes.c_void_p(h), None, 0, 0, self.size, 500, 0x16)
        for _ in range(100):
            if ini.stat().st_mtime_ns != was:
                time.sleep(0.2)
                return
            time.sleep(0.1)
        raise RuntimeError("the game didn't save")

    def end(self) -> None:
        self.p.kill()  # as a crash: only what was saved counts
        self.p.wait()
        self.log.close()


def chain(cfg, folder: Path, first: int, last: int) -> tuple[list[str], int]:
    """Rounds first..last on one settings file; what was lost, and how many values were compared."""
    folder.mkdir(parents=True, exist_ok=True)
    ini, table, lost, seen = folder / "settings.ini", rows(), [], 0
    at = lambda values, k: values[k % len(values)]  # noqa: E731
    want = {k: at(v, first) for k, v in table.items()}
    other = {k: at(v, first) for k, v in OTHERS.items()}
    ini.write_text("".join(f"{k}={v}\n" for k, v in (want | other | {"YW4_WINDOW": "windowed", "YW4_WINDOW_SIZE": "800x450"}).items()))
    for k in range(first, last + 1):
        g = Game(cfg, folder, ini, 840 + 20 * (k % 7))
        try:
            now = g.ask("")
            for name, v in want.items():
                seen += 1
                if now.get(name) != v:
                    lost.append(f"round {k}: {name} was {v}, is {now.get(name)} after the restart")
            now = g.ask("\n".join(f"{n}={at(v, k + 1)}" for n, v in table.items()))
            want = {n: now[n] for n in table}  # what the page shows: an option this PC can't run is passed over
            g.save(ini)
        finally:
            g.end()
        saved = read(ini)
        for name, v in (other | want).items():
            seen += 1
            if saved.get(name) != v:
                lost.append(f"round {k}: {name} is {v} in the game, {saved.get(name)} in the file")
        other = {n: at(v, k + 1) for n, v in OTHERS.items()}
        ini.write_text("".join(f"{a}={b}\n" for a, b in (saved | other).items()))
    return lost, seen


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--chains", type=int, default=2, help="games at a time")
    args = ap.parse_args()
    cfg = config.load()
    table = rows()
    rounds = max(len(v) for v in [*table.values(), *OTHERS.values()])
    work = cfg.work_dir / "shots_settings"
    print(f"{len(table)} rows and {len(OTHERS)} other settings, {rounds} rounds, {args.chains} at a time")
    ends = [round(i * rounds / args.chains) for i in range(args.chains + 1)]
    with concurrent.futures.ThreadPoolExecutor(args.chains) as pool:
        got = list(pool.map(lambda i: chain(cfg, work / str(i), ends[i], ends[i + 1] - 1 + (i < args.chains - 1)), range(args.chains)))
    lost = [ln for g in got for ln in g[0]]
    print("\n".join(lost) or "nothing lost", f"\n{sum(g[1] for g in got)} values compared")
    return 1 if lost else 0


if __name__ == "__main__":
    sys.exit(main())
