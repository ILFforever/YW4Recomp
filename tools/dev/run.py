"""One test run of the built game from a fresh copy of a save, then the log's summary lines.

    python -m tools.dev.run [--save DIR] [--replay FILE] [--seconds N] [--exit] [--shots 1800,1900]
                            [--shot-dir DIR] [--grep TEXT] [ENV=value ...]

The save directory is copied to <work>/testsaves/save_run first, so every run starts in the same place
(the game autosaves). ENV=value pairs go to the game's environment (docs/debugging.md). Refuses to run
while another yw4.exe is running: a second game spoils timings and the build can't replace the exe.
Prints the log's path and the lines matching --grep (default: the summaries of the passes and perf).
Use that path to read the log later: `ls -t work/logs` in Git Bash does not list the newest file first.

Examples:
    python -m tools.dev.run --save work/testsaves/save_school --exit YW4_GBUFFER=check
    python -m tools.dev.run --replay work/inputs/walk.txt --exit YW4_SHADOWS=native --shots 1400,1440
    python -m tools.dev.run --save work/testsaves/save_base_lategame --seconds 0 --record 60   (play a route)
    python -m tools.dev.run --save work/testsaves/save_base_lategame --replay work/inputs/rec_<time>.txt --exit

A recording made without --record ran on the wall clock once the replay handed over: it drifts when replayed.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

from tools.yw4 import config

DEFAULT_GREP = ("gbuffer: check", "world =", "shadows: frame", "perf, whole run", "game work ms", "GPU busy ms",
                "gpu: pipeline took", "gpu_stop", "fatal")


def game_running() -> bool:
    if os.name != "nt":
        return subprocess.run(["pgrep", "-x", "yw4"], capture_output=True).returncode == 0
    r = subprocess.run(["tasklist", "/FI", "IMAGENAME eq yw4.exe"], capture_output=True, text=True)
    return "yw4.exe" in r.stdout


def recorded_hz(replay: Path) -> int | None:
    """The frame clock step of a recording made with --record (its first line, "# frame clock hz N"), else None."""
    try:
        with open(replay, encoding="utf-8", errors="ignore") as f:
            first = f.readline().split()
    except OSError:
        return None
    if first[:4] == ["#", "frame", "clock", "hz"] and len(first) == 5 and first[4].isdigit():
        return int(first[4])
    return None


def run(cfg: config.Config, save: Path | None, replay: Path | None, seconds: int, exit_at_end: bool,
        env_pairs: list[str], shots: str | None = None, shot_dir: Path | None = None,
        log: Path | None = None, outcome: dict | None = None, record_hz: int | None = None) -> Path:
    """One run; returns the path of the log it wrote (stdout and stderr of the game). `outcome`, when given, gets
    "returncode" (None when the time limit stopped the game) and "timed_out". `record_hz`: a recording that replays
    exactly (--record): the game on the frame clock for the whole run, live play too, each frame 1/record_hz s."""
    if game_running():
        sys.exit("yw4.exe is running: close it first")
    run_save = cfg.work_dir / "testsaves" / "save_run"
    if save:
        shutil.rmtree(run_save, ignore_errors=True)
        shutil.copytree(save, run_save)
    env = dict(os.environ)
    env.setdefault("YW4_AUDIO", "0")
    env.setdefault("YW4_SETTINGS_FILE", "none")  # the owner's settings.ini stays out of test runs, and unchanged
    env.setdefault("YW4_MOUSE", "0")  # the game doesn't take the mouse: the owner can use the PC meanwhile
    env.setdefault("YW4_LOG_KEEP", "0")  # test runs keep every log and perf file (players keep their last 5; --prune)
    env.setdefault("YW4_PERF", "1")  # and write the per-frame CSV (scene.py and minimap.py read it; players don't get it)
    for k, v in cfg.dlc_env().items():  # the owner's DLC folder ([input] dlc_dir); the game checks each file
        env.setdefault(k, v)
    if replay:
        env["YW4_REPLAY"] = str(replay)
        # a recording made with --record: replayed with the frame clock step it was played at
        hz = recorded_hz(replay)
        if hz:
            env.setdefault("YW4_REPLAY_HZ", str(hz))
    if record_hz:
        env["YW4_FRAME_CLOCK"] = "1"
        env["YW4_REPLAY_HZ"] = str(record_hz)
        env["YW4_FPS"] = str(record_hz)  # the game's limit at that rate: it then plays at normal speed
    if exit_at_end:
        env["YW4_REPLAY_EXIT"] = "1"
    if shots:
        env["YW4_SCREENSHOTS"] = shots
    if shot_dir:
        env["YW4_SCREENSHOT_DIR"] = str(shot_dir)
    for pair in env_pairs:
        k, _, v = pair.partition("=")
        env[k] = v
    if env["YW4_SETTINGS_FILE"] == "none":  # test runs: one fixed size (the game's default follows the monitor)
        env.setdefault("YW4_FPS", "30")  # and the game's 30 frames/s, so frame numbers in replays and shots keep their timing
        env.setdefault("YW4_WINDOW_SIZE", "1280x720")
    exe = cfg.work_dir / "build" / ("yw4.exe" if os.name == "nt" else "yw4")
    log = log or cfg.work_dir / "logs" / f"dev_run_{time.strftime('%Y%m%d_%H%M%S')}.log"
    log.parent.mkdir(parents=True, exist_ok=True)
    args = [str(exe), str(cfg.work_dir / "exefs"), str(cfg.romfs_dir), str(run_save if save else cfg.work_dir / "save")]
    with open(log, "wb") as out:
        try:
            done = subprocess.run(args, env=env, stdout=out, stderr=subprocess.STDOUT, timeout=seconds or None)
            if outcome is not None:
                outcome.update(returncode=done.returncode, timed_out=False)
        except subprocess.TimeoutExpired:
            if outcome is not None:  # the run's time is up; the log has what it wrote
                outcome.update(returncode=None, timed_out=True)
    return log


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--save", type=Path, help="save directory to start from (copied first); default: work/save as is")
    ap.add_argument("--replay", type=Path, default=Path("work/inputs/load_save.txt"),
                    help="input replay (default: presses through the title into the save)")
    ap.add_argument("--seconds", type=int, default=120, help="stop the game after this long (0: when you close it)")
    ap.add_argument("--exit", action="store_true", help="quit when the replay ends (YW4_REPLAY_EXIT)")
    ap.add_argument("--shots", help="screenshot frames, comma separated")
    ap.add_argument("--shot-dir", type=Path)
    ap.add_argument("--grep", action="append", help="log lines to print (repeatable)")
    ap.add_argument("--record", type=int, nargs="?", const=60, metavar="HZ",
                    help="play a route to replay exactly: the game steps 1/HZ s a frame (default 60; set the game's "
                         "frame rate limit to HZ so it plays at normal speed); the recording is "
                         "work/inputs/rec_<time>.txt, a whole replay (title presses included) for --replay")
    ap.add_argument("env", nargs="*", help="ENV=value for the game")
    a = ap.parse_args(argv)
    cfg = config.load()
    log = run(cfg, a.save, a.replay, a.seconds, a.exit, a.env, a.shots, a.shot_dir, record_hz=a.record)
    print(log)
    want = tuple(a.grep) if a.grep else DEFAULT_GREP
    for line in log.read_text(errors="ignore").splitlines():
        if any(w in line for w in want):
            print(" ", line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
