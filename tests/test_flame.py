"""tools/yw4/flame.py: a small recording read into the page and the printed tables."""
import json
import sys

from tools.yw4 import flame


def test_flame_page(tmp_path, monkeypatch, capsys):
    rec = tmp_path / "stacks_t.txt"
    sysbit = flame.SYSTEM
    rec.write_text(
        "# samples 100 cut 0 lost 0 stopped_us_avg 5.0 stopped_us_max 9.0\nthread 80000000 20\n"
        "node 1 80000000 10 0\nnode 2 1 20 6\nnode 3 2 20 1\n"  # f_a -> f_b (6) -> f_b again (1)
        f"node 4 1 {0x7000 | sysbit:x} 3\n"  # f_a -> a wait
        f"node 5 1 {0x7100 | sysbit:x} 2\n"  # f_a -> a DLL function without a name
        "module 6000 4000 C:\\x\\ntdll.dll\n", encoding="utf-8")
    exe = tmp_path / "yw4.exe"
    exe.write_bytes(b"")
    import os
    os.utime(exe, (1, 1))
    monkeypatch.setattr(flame, "symbols", lambda _: ([0x10, 0x20], ["f_a", "f_b"]))
    monkeypatch.setattr(flame, "exports", lambda _: ([0xFF0], ["NtWaitForSingleObject"]))
    monkeypatch.setattr(flame, "thread_labels", lambda *_: {20: "Render thread 20"})
    monkeypatch.setattr(sys, "argv", ["flame", str(rec), "--exe", str(exe)])
    assert flame.main() == 0
    out = capsys.readouterr().out
    assert "12 samples kept, 75% of them busy" in out  # 9 busy, 3 waiting
    rows = {ln.split()[-1]: ln.split()[:2] for ln in out.splitlines() if ln.rstrip().endswith(("f_a", "f_b", "ntdll.dll"))}
    assert rows["f_a"] == ["0.00%", "100.00%"]
    assert rows["f_b"] == ["77.78%", "77.78%"]  # the call to itself is not counted twice
    assert rows["ntdll.dll"][0] == "22.22%"
    page = (tmp_path / "flame_t.html").read_text(encoding="utf-8")
    data = json.loads(page.split("const D=", 1)[1].split(";\n", 1)[0])
    assert data["threads"][0]["label"].startswith("Render thread 20")

    os.utime(exe)
    os.utime(rec, (1, 1))
    try:
        flame.main()
        raise AssertionError("an exe newer than the recording was read")
    except SystemExit as e:
        assert "newer" in str(e)
