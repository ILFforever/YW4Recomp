"""Makes a mod with the characters' colour textures upscaled by Real-ESRGAN, from the owner's own files.

    python -m tools.yw4.upscale --esrgan EXE --texconv EXE [--only 'c0002*,y0101*'] [--gpu N]

The mod goes to <work>/upscale/<name> (or --out). It holds game data: it is for the owner's own use, never for the
repository. Install: put the folder in the mods folder (docs/debugging.md, YW4_MODS). Needs Pillow and numpy.

Stages, each kept in <work>/upscale so a stopped run goes on where it was:
  1. read the characters' .g4tx from chara.cpk (with the runtime's own C reader, compiled to a DLL);
  2. every colour texture to a PNG named by its content (a texture shared by two models is upscaled once), with a
     wrapped border so that tiled textures keep matching at their edges;
  3. Real-ESRGAN (always x4, what the model is trained for), then down to the wanted size;
  4. texconv: mip levels and the format the texture had (BC1 or BC7);
  5. the .g4tx again with the new textures, all others byte for byte, and cpk_list with the files freed.

Colour textures (name ending in a number: c00020000_10) and shading textures (_10oc). The shading ones hold drawn
detail: a face's nose and mouth, hair, folds. Their channels are separate maps, so each is upscaled as a grey picture.
The others stay as they are, an art upscaler would invent values in them: _nml normals, _sp / _spm highlights.
"""

from __future__ import annotations

import argparse
import ctypes as C
import fnmatch
import hashlib
import io
import os
import re
import shutil
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

from tools.yw4 import config, cpk

REPO = Path(__file__).resolve().parents[2]
CHARA = "data/common/chara/chara.cpk"
LIST = "data/cpk_list.cfg.bin"
COLOUR = re.compile(r"^[a-z]\d+_(wc)?\d+$")
SHADING = re.compile(r"^[a-z]\d+_(wc)?\d+oc$")
FORMATS = {0x42: (8, 71, "BC1_UNORM"), 0x4D: (16, 98, "BC7_UNORM")}  # NVN format: bytes a block, DXGI number, name
PAD = 16
THREADS = 6


class TexLayout(C.Structure):  # runtime/src/tegra.h
    _fields_ = [(n, C.c_uint32) for n in ("width", "height", "depth", "layers", "levels")] + [
        ("fmt", C.c_void_p), ("bh", C.c_uint32), ("bd", C.c_uint32)]


class LevelLayout(C.Structure):
    _fields_ = [("offset", C.c_uint64)] + [(n, C.c_uint32) for n in ("w", "h", "d", "wb", "hb", "bh", "bd")]


def load_native(cc: str, out: Path) -> C.CDLL:
    """The runtime's archive reader and texture layout, so there is one version of each."""
    src = [REPO / "runtime/src/modmerge.c", REPO / "runtime/src/tegra.c"]
    if not out.exists() or out.stat().st_mtime < max(s.stat().st_mtime for s in src):
        subprocess.run([cc, "-O2", "-shared", *(["-fPIC"] if os.name != "nt" else ["-Wl,--export-all-symbols"]),
                        "-o", str(out), *map(str, src)], check=True)
    lib = C.CDLL(str(out.resolve()))
    lib.cpk_read_file.restype = C.c_void_p
    lib.cpk_read_file.argtypes = [C.c_char_p, C.c_char_p, C.POINTER(C.c_size_t)]
    lib.nvn_format_info.restype = C.c_void_p
    lib.tegra_layout_init.argtypes = [C.POINTER(TexLayout)]
    lib.tegra_level.restype, lib.tegra_level.argtypes = LevelLayout, [C.POINTER(TexLayout), C.c_uint32]
    lib.tegra_total_size.restype, lib.tegra_total_size.argtypes = C.c_uint64, [C.POINTER(TexLayout)]
    region = [C.POINTER(TexLayout), C.c_char_p] + [C.c_uint32] * 8 + [C.c_char_p]
    lib.tegra_read_region.argtypes = lib.tegra_write_region.argtypes = region
    return lib


BLOCK_HEIGHT = 0x74  # in the NXTCH header: log2 of the GOBs in a block. The game reads the texels by it


def layout(lib, w: int, h: int, fmt: int, levels: int, block_height: int | None = None) -> TexLayout:
    t = TexLayout(w, h, 1, 1, levels, lib.nvn_format_info(fmt))
    lib.tegra_layout_init(t)
    if block_height is not None:
        t.bh = block_height
    return t


def split(d: bytes) -> tuple[int, list[dict]]:
    """A .g4tx: where its texture data starts and its textures (descriptor offset, name, NXTCH chunk)."""
    u = lambda o: struct.unpack_from("<H", d, o)[0]
    if d[:4] != b"G4TX":
        raise ValueError("not a G4TX file")
    base, count = 4 * u(0x0A), u(0x20)
    names = base + 4 * u(0x46)
    start = d.index(b"NXTCH000")
    out = []
    for i in range(count):
        o = 0x60 + 0x30 * i
        off, size = struct.unpack_from("<II", d, o + 4)
        chunk = d[start + off:start + off + size]
        if chunk[:8] != b"NXTCH000":
            raise ValueError(f"texture {i}: no NXTCH000")
        w, h, _, _, fmt, levels = struct.unpack_from("<6I", chunk, 0x14)
        at = names + u(names + 2 * i)
        out.append(dict(desc=o, name=d[at:d.index(b"\0", at)].decode("ascii"), chunk=chunk, w=w, h=h, fmt=fmt,
                        levels=levels, key=hashlib.sha256(chunk).hexdigest()[:24]))
    return start, out


def join(d: bytes, start: int, tex: list[dict]) -> bytes:
    head, body = bytearray(d[:start]), bytearray()
    for t in tex:
        body += b"\0" * (-len(body) % 0x100)
        struct.pack_into("<II", head, t["desc"] + 4, len(body), len(t["chunk"]))
        head[t["desc"] + 0x11] = t["levels"]
        struct.pack_into("<HH", head, t["desc"] + 0x18, t["w"], t["h"])
        body += t["chunk"]
    struct.pack_into("<I", head, 0x2C, len(body))
    return bytes(head + body)


def to_image(lib, t: dict) -> Image.Image:
    lay = layout(lib, t["w"], t["h"], t["fmt"], t["levels"], struct.unpack_from("<I", t["chunk"], BLOCK_HEIGHT)[0])
    lv = lib.tegra_level(lay, 0)
    bpb, dxgi, _ = FORMATS[t["fmt"]]
    lin = C.create_string_buffer(lv.wb * lv.hb * bpb)
    lib.tegra_read_region(lay, t["chunk"][0x100:], 0, 0, 0, 0, 0, lv.w, lv.h, 1, lin)
    dds = (b"DDS " + struct.pack("<7I", 124, 0x1007, t["h"], t["w"], len(lin.raw), 0, 1) + b"\0" * 44
           + struct.pack("<2I4s5I", 32, 4, b"DX10", 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0)
           + struct.pack("<5I", dxgi, 3, 0, 1, 0))
    return Image.open(io.BytesIO(dds + lin.raw)).convert("RGBA")


def planes(t: dict, src: np.ndarray) -> list[tuple[str, int | None]]:
    """The pictures to upscale for a texture: (file name, channel). Colour: one, all channels. Shading: one for each
    channel that isn't constant."""
    if COLOUR.match(t["name"]):
        return [(t["key"], None)]
    return [(f"{t['key']}_{c}", c) for c in range(3) if np.ptp(src[..., c]) > 4]


def finish(src: Image.Image, ups: list[tuple[int | None, Image.Image]], scale: int) -> Image.Image:
    """The model's x4 pictures (with their border) to the wanted size. Their colours drift a little, which would show
    where two textures meet on a model, so the picture's average over each source area is moved back to the source's,
    and where the source is flat its exact colour is kept (one step off, and BC1 rounds it to another colour)."""
    w, h = src.size
    big = src.resize((w * scale, h * scale), Image.Resampling.NEAREST)
    out = np.asarray(big, np.float32).copy()
    for c, up in ups:
        up = up.crop((PAD * 4, PAD * 4, (PAD + w) * 4, (PAD + h) * 4))
        if scale != 4:
            up = up.resize(big.size, Image.Resampling.BOX)
        if c is None:
            out[...] = np.asarray(up.convert("RGBA"), np.float32)
        else:
            out[..., c] = np.asarray(up.convert("L"), np.float32)
    now = Image.fromarray(out.astype(np.uint8))
    blur = (max(1, w // 8), max(1, h // 8))  # 8 texels: the average, not the source's block noise
    a = np.asarray(src.resize(blur, Image.Resampling.BOX), np.float32)
    b = np.asarray(now.resize(blur, Image.Resampling.BOX), np.float32)
    drift = np.stack([np.asarray(Image.fromarray(a[..., c] - b[..., c]).resize(big.size, Image.Resampling.BILINEAR))
                      for c in range(3)], -1)
    out[..., :3] += np.clip(drift, -24, 24)
    rgb = src.convert("RGB")
    hi, lo = (np.asarray(rgb.filter(f(5)), np.int16) for f in (ImageFilter.MaxFilter, ImageFilter.MinFilter))
    flat = np.asarray(Image.fromarray((hi - lo).max(-1) <= 3).resize(big.size, Image.Resampling.NEAREST))
    out[flat] = np.asarray(big, np.float32)[flat]
    if src.getextrema()[3][0] == 255:
        out[..., 3] = 255
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8))


def _flat_pairs(bits: int) -> np.ndarray:
    """For each 8-bit value the endpoints (a, b) whose mix (2a + b) / 3 is nearest to it. Near endpoints first: cards
    differ a little in how they mix far ones."""
    full = (1 << bits) - 1
    e = np.array([(v << (8 - bits)) | (v >> (2 * bits - 8)) for v in range(full + 1)], np.float32)
    mix = (2 * e[:, None] + e[None, :]) / 3
    err = np.abs(mix[None] - np.arange(256, dtype=np.float32)[:, None, None]) + 0.03 * np.abs(e[:, None] - e[None, :])
    return np.stack(np.unravel_index(err.reshape(256, -1).argmin(1), mix.shape), -1).astype(np.uint32)


FLAT5, FLAT6 = _flat_pairs(5), _flat_pairs(6)


def fix_flat_bc1(blocks: bytes, im: np.ndarray) -> bytes:
    """texconv rounds a flat block to a 5-6-5 colour, up to 4 of 255 off: whole faces got greyer. The game's own
    encoder mixes two endpoints and hits the colour within 1. The same here for every nearly flat block."""
    h, w = im.shape[:2]
    if w % 4 or h % 4:
        return blocks
    b = im.reshape(h // 4, 4, w // 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 4)
    lo, hi = b.min(1), b.max(1)
    flat = ((hi - lo)[:, :3].max(1) <= 6) & (lo[:, 3] == 255)
    v = np.floor(b[flat][..., :3].mean(1) + 0.5).astype(np.int64)
    r, g, bl = FLAT5[v[:, 0]], FLAT6[v[:, 1]], FLAT5[v[:, 2]]
    c0, c1 = ((r[:, i] << 11 | g[:, i] << 5 | bl[:, i]) for i in (0, 1))
    # four-colour mode needs c0 > c1: swapped, the same mix is index 3; both equal, index 0 is the colour
    bits = np.where(c0 > c1, 0xAAAAAAAA, np.where(c0 < c1, 0xFFFFFFFF, 0)).astype("<u4")
    out = np.frombuffer(blocks, "<u4").reshape(-1, 2).copy()
    out[flat] = np.stack([(np.maximum(c0, c1) | np.minimum(c0, c1) << 16).astype("<u4"), bits], -1)
    return out.tobytes()


def new_chunk(lib, t: dict, dds: bytes, scale: int, pic: np.ndarray) -> dict:
    """The texture's NXTCH chunk with the levels of a DDS (linear) in the Switch's layout."""
    bpb = FORMATS[t["fmt"]][0]
    at = 4 + 124 + (20 if dds[84:88] == b"DX10" else 0)
    h, w = struct.unpack_from("<II", dds, 12)
    levels = struct.unpack_from("<I", dds, 28)[0]
    if (w, h) != (t["w"] * scale, t["h"] * scale):
        raise ValueError(f"{t['name']}: the DDS is {w}x{h}")
    lay = layout(lib, w, h, t["fmt"], levels)
    size = lib.tegra_total_size(lay)
    size += -size % 0x200
    raw = C.create_string_buffer(size)
    offs = []
    for i in range(levels):
        lv = lib.tegra_level(lay, i)
        n = lv.wb * lv.hb * bpb
        blocks = dds[at:at + n]
        if bpb == 8:
            if i:
                half = pic.shape[:2] == (2 * lv.h, 2 * lv.w)
                pic = pic.reshape(lv.h, 2, lv.w, 2, 4).mean((1, 3)) if half else pic[:1, :1]
            blocks = fix_flat_bc1(blocks, pic)
        lib.tegra_write_region(lay, raw, i, 0, 0, 0, 0, lv.w, lv.h, 1, blocks)
        offs.append(lv.offset)
        at += n
    if at != len(dds):
        raise ValueError(f"{t['name']}: {len(dds) - at} bytes left in the DDS")
    head = bytearray(t["chunk"][:0x100])
    struct.pack_into("<I", head, 8, size)
    struct.pack_into("<II", head, 0x14, w, h)
    struct.pack_into("<II", head, 0x28, levels, size)
    struct.pack_into(f"<{levels}I", head, 0x30, *offs)
    struct.pack_into("<I", head, BLOCK_HEIGHT, lay.bh)
    return dict(t, w=w, h=h, levels=levels, chunk=bytes(head) + raw.raw)


def free_in_list(b: bytes, files: dict[str, int]) -> tuple[bytes, int]:
    """cpk_list with these files' archive emptied (the game then reads them loose) and their sizes set. Entry:
    name crc, value count, types (2 bits each, padded to 4), values: path, archive, size (as romfs.c cpk_entries)."""
    out = bytearray(b)
    count, st, _ = struct.unpack_from("<III", b, 0)
    empty = b.index(b"\0", st) - st
    p, n, found = 16, 0, set()
    for _ in range(count):
        k = b[p + 4]
        is_file = k == 3 and b[p + 5] & 0xF == 0  # path and archive are strings
        p = (p + 5 + (k + 3) // 4 + 3) & ~3
        if is_file:
            at = st + struct.unpack_from("<I", b, p)[0]
            path = b[at:b.index(b"\0", at)].decode("utf-8", "replace")
            if path in files:
                struct.pack_into("<II", out, p + 4, empty, files[path])
                found.add(path)
                n += 1
        p += 4 * k
    missing = set(files) - found
    if missing:
        raise ValueError(f"{len(missing)} files are not in cpk_list: {sorted(missing)[:3]}")
    return bytes(out), n


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--esrgan", type=Path, required=True, help="realesrgan-ncnn-vulkan executable")
    ap.add_argument("--texconv", type=Path, required=True, help="DirectXTex texconv.exe")
    ap.add_argument("--only", default="c*,y*,x*,w*", help="models, comma-separated patterns (default: characters)")
    ap.add_argument("--model", default="realesr-animevideov3",
                    help="realesrgan-x4plus-anime is the bigger one: 4x slower, with halos round dark lines")
    ap.add_argument("--gpu", default="auto", help="Real-ESRGAN's GPU number")
    ap.add_argument("--tile", type=int, default=0, help="tile size, 0 = the tool's choice; 64 for an integrated GPU, "
                    "where the tool otherwise runs out of video memory and crashes")
    ap.add_argument("--scale", type=int, choices=(2, 4), default=4)
    ap.add_argument("--max", type=int, default=2048, help="largest side; a bigger result is made x2 or left as it is")
    ap.add_argument("--out", type=Path, help="the mod's folder")
    a = ap.parse_args()

    cfg = config.load()
    work = Path(cfg.work_dir) / "upscale"
    png, up, fin, dds = (work / a.model / n for n in ("in", "x4", "final", "dds"))
    for p in (png, up, fin, dds):
        p.mkdir(parents=True, exist_ok=True)
    lib = load_native(str(cfg.cc), work / ("yw4tex.dll" if os.name == "nt" else "yw4tex.so"))
    romfs = Path(cfg.romfs_dir)
    entries = {f.path: f for f in cpk.list_files(romfs / CHARA).files if f.path.endswith(".g4tx")
               and any(fnmatch.fnmatch(Path(f.path).stem, p.strip()) for p in a.only.split(","))}

    def read(path: str) -> bytes:
        n = C.c_size_t()
        p = lib.cpk_read_file(str(romfs / CHARA).encode(), path.encode(), n)
        if not p or n.value != entries[path].extract_size:
            raise ValueError(f"{path}: can't be read from {CHARA}")
        return C.string_at(p, n.value)

    def scale_of(t: dict) -> int:
        big = max(t["w"], t["h"])
        # under 16 texels: a flat colour. Not a multiple of 4: no such colour texture in the game
        wanted = COLOUR.match(t["name"]) or SHADING.match(t["name"])
        if not wanted or t["fmt"] not in FORMATS or min(t["w"], t["h"]) < 16 or t["w"] % 4 or t["h"] % 4:
            return 1
        return next((s for s in (4, 2) if s <= a.scale and big * s <= a.max), 1)

    with ThreadPoolExecutor(THREADS) as ex:
        models = dict(zip(entries, ex.map(lambda p: (lambda d: (d, *split(d)))(read(p)), entries)))
        todo = {(t["key"], s): t for _, _, tex in models.values() for t in tex if (s := scale_of(t)) > 1}
        print(f"{len(models)} models, {len(todo)} colour and shading textures to upscale")

        def export(t: dict) -> list[str]:
            src = np.asarray(to_image(lib, t))
            names = planes(t, src)
            for name, c in names:
                if not (png / f"{name}.png").exists():
                    pad = np.pad(src, ((PAD, PAD), (PAD, PAD), (0, 0)), "wrap")
                    Image.fromarray(pad if c is None else pad[..., c]).convert("RGBA" if c is None else "RGB").save(
                        png / f"{name}.png")
            return [name for name, _ in names]
        pictures = sorted({n for names in ex.map(export, todo.values()) for n in names})

        # only what is missing, from a folder of its own: the tool takes a folder and does everything in it
        left = [n for n in pictures if not (up / f"{n}.png").exists()]
        if left:
            batch, part = work / a.model / "batch", work / a.model / "part"
            for p in (batch, part):
                shutil.rmtree(p, ignore_errors=True)
                p.mkdir()
            for n in left:
                shutil.copy(png / f"{n}.png", batch)
            print(f"Real-ESRGAN: {len(left)} pictures", flush=True)
            try:
                tile = ["-t", str(a.tile), "-j", "1:1:1"] if a.tile else []
                subprocess.run([str(a.esrgan.resolve()), "-i", str(batch.resolve()), "-o", str(part.resolve()),
                                "-n", a.model, "-s", "4", "-g", a.gpu, *tile,
                                "-m", str(a.esrgan.resolve().parent / "models")],
                               stderr=subprocess.DEVNULL, check=True)
            finally:
                for p in part.glob("*.png"):  # a picture cut off half-way doesn't open
                    try:
                        with Image.open(p) as im:
                            im.load()
                    except OSError:
                        continue
                    shutil.move(p, up / p.name)
                shutil.rmtree(batch), shutil.rmtree(part)

        def fit(item) -> None:
            (key, s), t = item
            if not (fin / f"{key}_x{s}.png").exists():
                src = to_image(lib, t)
                ups = [(c, Image.open(up / f"{name}.png")) for name, c in planes(t, np.asarray(src))]
                finish(src, ups, s).save(fin / f"{key}_x{s}.png", compress_level=1)
        list(ex.map(fit, todo.items()))

    groups: dict[tuple, list[Path]] = {}
    for (key, s), t in todo.items():
        if not (dds / f"{key}_x{s}.dds").exists():
            levels = min(t["levels"] + (1 if s == 2 else 2), max(t["w"], t["h"]).bit_length() + s // 2)
            groups.setdefault((FORMATS[t["fmt"]][2], levels), []).append(fin / f"{key}_x{s}.png")

    def encode(job) -> None:
        n, name, levels, files = job
        flist = work / f"texconv_{n}.txt"
        flist.write_text("\n".join(str(f.resolve()) for f in files))
        # --ignore-srgb: the game's textures are UNORM and the PNGs hold the same numbers
        subprocess.run([str(a.texconv.resolve()), "-nologo", "-y", "--ignore-srgb", "-f", name, "-m", str(levels),
                        "-nogpu", "-bc", "uq", "-sepalpha", "-o", str(dds.resolve()), "-flist", str(flist.resolve())],
                       stdout=subprocess.DEVNULL, check=True)
        flist.unlink()

    # small lists, a few texconv at once: one alone leaves most of the processor idle on BC1
    jobs = [(g, name, levels, files[i:i + 16]) for g, (name, levels, files, i) in enumerate(
        (n, lv, fs, i) for (n, lv), fs in groups.items() for i in range(0, len(fs), 16))]
    if jobs:
        print(f"texconv: {sum(len(j[3]) for j in jobs)} textures", flush=True)
    with ThreadPoolExecutor(3) as ex:
        list(ex.map(encode, jobs))

    out = a.out or work / "HD Characters"

    def build(item) -> tuple[str, int, int]:
        path, (d, start, tex) = item
        new = []
        for t in tex:
            f = f"{t['key']}_x{scale_of(t)}"
            new.append(new_chunk(lib, t, (dds / f"{f}.dds").read_bytes(), scale_of(t),
                                 np.asarray(Image.open(fin / f"{f}.png").convert("RGBA"), np.float32))
                       if scale_of(t) > 1 else t)
        if all(n is t for n, t in zip(new, tex)):
            return path, 0, 0
        data = join(d, start, new)
        p = out / "romfs" / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return path, len(data), len(d)

    with ThreadPoolExecutor(THREADS) as ex:
        built = [b for b in ex.map(build, models.items()) if b[1]]
    sizes, before = {p: n for p, n, _ in built}, sum(b for _, _, b in built)
    lst, n = free_in_list((romfs / LIST).read_bytes(), sizes)
    (out / "romfs" / LIST).write_bytes(lst)
    print(f"{out}: {len(sizes)} models, {before >> 20} -> {sum(sizes.values()) >> 20} MiB, {n} cpk_list entries freed")


if __name__ == "__main__":
    main()
