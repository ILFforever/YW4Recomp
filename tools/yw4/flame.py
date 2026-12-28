"""Draw a flame graph from a run with YW4_PROFILE_STACKS=1 (runtime/src/profile.c).

    python -m tools.dev.scene busy --task flame --frames 5000 YW4_FPS=0 YW4_PROFILE=hitch YW4_PROFILE_HITCH_MS=0 \\
        YW4_PROFILE_FROM=3000 YW4_PROFILE_STACKS=1
    python -m tools.yw4.flame [work/perf/stacks_<time>.txt] [--top N] [--callers FUNCTION]

Reads the newest recording by default and writes flame_<time>.html next to it: one page, no network. Width is
time, a box's children are the functions it called. It must be read with the yw4.exe that made it: a rebuilt exe has
other addresses, so an exe newer than the recording is refused (--force reads it anyway).

--top prints the functions by their own time and by time with everything they call; --callers prints who calls a
function. Samples whose innermost function is a Windows wait count as waiting, not as work. Functions that were
inlined, and callers that ended in a jump to the next function, are not in the chain. The page holds names from the
game's code, so it stays in work/ (never commit it).
"""

from __future__ import annotations

import argparse
import bisect
import collections
import json
import re
import subprocess
import sys
from pathlib import Path

from recomp import check

from .profile import group, symbols

ROOT = Path(__file__).resolve().parents[2]
SYSTEM = 1 << 63
CUT = 1 << 62
TAG = 1 << 61
LAYERS = {1: "shadow cascades", 2: "G-buffer", 0: "main view"}  # docs/frame.md
WAITS = re.compile(r"^(Nt|Zw)(WaitFor|Delay|SignalAndWait|RemoveIoCompletion|User(MsgWait|GetMessage|WaitMessage)|YieldExec)")
KINDS = {"game code (main)": 0, "game code (sdk)": 1, "runtime: graphics": 2}


def exports(dll: str) -> tuple[list[int], list[str]]:
    """A DLL's exported functions by offset; empty for one that can't be read."""
    tool = Path(check.host_cc()).with_name("llvm-readobj.exe")
    out = subprocess.run([str(tool), "--coff-exports", dll], capture_output=True, text=True, errors="replace").stdout
    found = {int(rva, 16): name for name, rva in re.findall(r"Name: (\S+)\s+RVA: 0x([0-9A-Fa-f]+)", out)}
    at = sorted(found)
    return at, [found[a] for a in at]


class Names:
    """The function a node's address belongs to."""

    def __init__(self, exe: Path, modules: list[tuple[int, int, str]]):
        self.addrs, self.names = symbols(exe)
        self.modules = sorted(modules)
        self.exports: dict[str, tuple[list[int], list[str]]] = {}

    def of(self, at: int) -> tuple[str, int]:
        if at == CUT:
            return "(start of the chain not found)", 4
        if at & TAG and not at & SYSTEM:
            kind, first, last = at >> 32 & 0xFF, at >> 16 & 0xFFFF, at & 0xFFFF
            what = "lit materials" if (kind, first, last) == (0, 0, 2) else LAYERS.get(kind, "other")
            return f"[layer: {what}, kind {kind}, keys {first}..{last}]", 5
        if not at & SYSTEM:
            i = bisect.bisect_right(self.addrs, at) - 1
            name = self.names[i] if i >= 0 else f"exe+{at:x}"
            return name, KINDS.get(group(name), 3)
        at &= ~SYSTEM
        i = bisect.bisect_right(self.modules, (at, 1 << 62, "")) - 1
        if i < 0 or at >= self.modules[i][0] + self.modules[i][1]:
            return "(unknown code)", 4
        base, _, path = self.modules[i]
        dll = re.split(r"[\\/]", path)[-1]
        if path not in self.exports:
            self.exports[path] = exports(path)
        starts, names = self.exports[path]
        j = bisect.bisect_right(starts, at - base) - 1
        # a system call's stub has no unwind data: its address is the one after the call, inside the stub
        if j >= 0 and (starts[j] == at - base or names[j].startswith(("Nt", "Zw")) and at - base - starts[j] < 0x20):
            return f"{names[j]} [{dll}]", 4
        return dll, 4


def thread_labels(stacks: Path, given: Path | None) -> dict[int, str]:
    """What each guest thread does, from the log of the run that made this recording."""
    logs = [given] if given else sorted([*ROOT.glob("work/shots_*/*/run.log"), *ROOT.glob("work/logs/*.log")],
                                        key=lambda p: -p.stat().st_mtime)[:40]
    for log in logs:
        text = log.read_text(encoding="utf-8", errors="replace")
        if given or stacks.name in text:
            from tools.dev.bench import thread_name, thread_roles
            return {t: thread_name(t, r["role"]) for t, r in thread_roles(log).items() if t}
    return {}


def read(path: Path, exe: Path) -> tuple[dict, dict[int, int], dict[int, list], Names]:
    head: dict[str, float] = {}
    threads: dict[int, int] = {}
    modules, nodes = [], {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        p = line.split(maxsplit=4)
        if p[0] == "#":
            w = line.split()[1:]
            head = {k: float(v) for k, v in zip(w[::2], w[1::2])}
        elif p[0] == "thread":
            threads[int(p[1], 16)] = int(p[2])
        elif p[0] == "module":
            modules.append((int(p[1], 16), int(p[2], 16), line.split(maxsplit=3)[3]))
        elif p[0] == "node":
            nodes[int(p[1], 16)] = [int(p[2], 16), int(p[3], 16), int(p[4])]
    return head, threads, nodes, Names(exe, modules)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("stacks", nargs="?", type=Path)
    ap.add_argument("--exe", type=Path, default=ROOT / "work/build/yw4.exe")
    ap.add_argument("--log", type=Path, help="the run's log, for the threads' names (found by itself otherwise)")
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--callers", metavar="FUNCTION")
    ap.add_argument("--force", action="store_true", help="read it although yw4.exe was rebuilt since")
    args = ap.parse_args()
    path = args.stacks or max((ROOT / "work/perf").glob("stacks_*.txt"), key=lambda p: p.stat().st_mtime, default=None)
    if not path:
        sys.exit("no work/perf/stacks_*.txt: record one with YW4_PROFILE_STACKS=1")
    if args.exe.stat().st_mtime > path.stat().st_mtime and not args.force:
        sys.exit(f"{args.exe} is newer than {path.name}: the names would be wrong. Record again (or --force)")
    head, threads, nodes, names = read(path, args.exe)

    table: dict[tuple[str, int], int] = {}

    def index(name: str, kind: int) -> int:
        return table.setdefault((name, kind), len(table))

    # merge by name: [name, own samples, own samples that wait, {name: child}]
    calls: dict[int, list[int]] = collections.defaultdict(list)
    for n, (parent, _, _) in nodes.items():
        calls[parent].append(n)
    labels = thread_labels(path, args.log)
    roots: dict[str, list] = {}
    for t, guest in threads.items():
        label = labels.get(guest, f"Thread {guest}") if guest else "Our host threads"
        root = roots.setdefault(label, [index(label, 5), 0, 0, {}])
        todo = [(c, root) for c in calls[t]]
        while todo:
            n, into = todo.pop()
            _, at, count = nodes[n]
            name, kind = names.of(at)
            i = index(name, kind)
            if not (into[0] == i and kind == 4):  # one DLL's inner functions have no names: one box
                into = into[3].setdefault(i, [i, 0, 0, {}])
            into[1] += count
            if WAITS.match(name):
                into[2] += count
            todo += [(c, into) for c in calls[n]]

    own: collections.Counter[int] = collections.Counter()
    under: collections.Counter[int] = collections.Counter()
    callers: collections.Counter[tuple[int, int]] = collections.Counter()

    def finish(node: list, above: tuple[int, ...]) -> tuple[list, int]:
        """The page's form of a node, and its busy samples; counts the text's tables on the way."""
        i, count, wait, kids = node
        done = [finish(k, (*above, i)) for k in kids.values()]
        busy = count - wait + sum(b for _, b in done)
        own[i] += count - wait
        if i not in above:  # a function that calls itself counts once
            under[i] += busy
            if above:
                callers[i, above[-1]] += busy
        return [i, count, wait, [k for k, _ in done]], busy

    sys.setrecursionlimit(5000)
    out, busy_all = [], 0
    for label, root in roots.items():
        tree, busy = finish(root, ())
        out.append((busy, label, tree))
        busy_all += busy
    out.sort(key=lambda t: -t[0])
    name_list = [k for k, _ in sorted(table.items(), key=lambda kv: kv[1])]
    total = sum(count for _, _, count in nodes.values())  # kept ones: hitch mode drops the frames before its start
    note = (f"{total} samples kept, {100 * busy_all / max(total, 1):.0f}% of them busy, the rest waiting. Chains not "
            f"followed to their start: {int(head['cut'])} of {int(head['samples'])}. A sample held its thread {head['stopped_us_avg']:.0f} µs on average.")
    data = {"title": f"Yo-kai Watch 4 recomp: CPU flame graph, {path.stem.removeprefix('stacks_')}", "note": note,
            "names": name_list,
            "threads": [{"label": f"{label} ({100 * b / max(busy_all, 1):.0f}% of the busy time)", "tree": tree}
                        for b, label, tree in out if tree[3]]}
    page = (Path(__file__).with_name("flame.html")).read_text(encoding="utf-8")
    html = path.with_name(path.stem.replace("stacks_", "flame_") + ".html")
    html.write_text(page.replace("/*DATA*/null", json.dumps(data, separators=(",", ":")).replace("<", "\\u003c")), encoding="utf-8")

    pct = 100 / max(busy_all, 1)
    print(note)
    for b, label, _ in out:
        if b:
            print(f"  {b * pct:5.1f}%  {label}")
    if args.callers:
        for i, (name, _) in enumerate(name_list):
            if name == args.callers or name.split(" [")[0] == args.callers:
                print(f"{name}: {under[i] * pct:.2f}% of the busy time with what it calls, {own[i] * pct:.2f}% itself; called by")
                for (_, up), n in sorted(((k, n) for k, n in callers.items() if k[0] == i), key=lambda kv: -kv[1])[: args.top]:
                    print(f"  {n * pct:5.2f}%  {name_list[up][0]}")
    else:
        print(f"{'own time':>9} {'with calls':>11}")
        for i, n in own.most_common(args.top):
            print(f"  {n * pct:6.2f}% {under[i] * pct:10.2f}%  {name_list[i][0]}")
    print(f"flame graph: {html.resolve()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
