"""The town's signal lamps, redrawn: the pedestrians' red and green man and the cars' three lights.

    python -m tools.yw4.signal_create [--preview out.png]

The game's picture (the texture t101g_signal.1) is 32 x 32 texels for all five, so at 4K the red man is 6 x 11 texels
over ~50 x 100 pixels, with the compression's blocks showing. This is a drawing of ours, not made from the game's picture:
only where each lamp sits, its plain colour and how it darkens to its rim follow it, so it fits the game's models.

Output: runtime/assets/signal.bc7, 512 x 512 BC7 (mode 6, tools/yw4/gaiji_create.py) with its smaller levels down to
4 x 4, one after the other, linear rows of blocks. runtime/src/gpu_hd.c puts it in place of the game's."""

from __future__ import annotations

import argparse
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

from tools.yw4.gaiji_create import encode_block

OUT = Path(__file__).resolve().parents[2] / "runtime" / "assets" / "signal.bc7"
SIZE, GAME = 512, 32   # ours and the game's width; the drawing below is in the game's texels
SS = 4                 # drawn this much larger, then reduced
K = SIZE * SS / GAME
RED, GREEN, WHITE = (252, 4, 4), (4, 250, 252), (255, 255, 255)


def _curve(points: list[tuple[float, float]], n: int) -> list[float]:
    """A smooth curve through points (texel, 0..1), sampled at n places over the picture."""
    out = []
    for i in range(n):
        x = (i + 0.5) * GAME / n
        for (x0, v0), (x1, v1) in zip(points, points[1:]):
            if x0 <= x <= x1:
                t = (x - x0) / (x1 - x0)
                out.append(v0 + (v1 - v0) * t)
                break
        else:
            out.append(0.0)
    return out


def _panel(im: Image.Image, colour: tuple[int, int, int], x0: float) -> None:
    """A lit panel, darker to its rim; x0: where it starts."""
    across = _curve([(x0, 0), (x0 + 1, .2), (x0 + 2, .57), (x0 + 3, .9), (x0 + 4, 1), (x0 + 12, 1), (x0 + 13.3, .86),
                     (x0 + 14.4, .45), (x0 + 15.5, 0)], SIZE)
    down = _curve([(.5, 0), (1.5, .26), (2.5, .66), (3.5, .92), (4.5, 1), (13.3, 1), (14.5, .84), (15.5, .48), (16.5, .15),
                   (17.3, 0)], SIZE)
    a = Image.new("L", (SIZE, 1))
    a.putdata([round(255 * v) for v in across])
    d = Image.new("L", (1, SIZE))
    d.putdata([round(255 * v) for v in down])
    light = ImageChops.multiply(a.resize((SIZE, SIZE)), d.resize((SIZE, SIZE)))
    im.paste(ImageChops.add(im, Image.composite(Image.new("RGB", im.size, colour), Image.new("RGB", im.size), light)))


def _lamp(im: Image.Image, colour: tuple[int, int, int], cx: float, cy: float, r: float) -> None:
    """A round lamp with a soft rim."""
    m = Image.new("L", (SIZE, SIZE))
    put, k = m.load(), GAME / SIZE
    for y in range(int((cy - r - 2) / k), min(SIZE, int((cy + r + 2) / k))):
        for x in range(max(0, int((cx - r - 2) / k)), min(SIZE, int((cx + r + 2) / k))):
            far = (((x + .5) * k - cx) ** 2 + ((y + .5) * k - cy) ** 2) ** .5
            t = min(1.0, max(0.0, (r + .8 - far) / 1.6))
            put[x, y] = round(255 * t * t * (3 - 2 * t))
    im.paste(Image.new("RGB", im.size, colour), (0, 0), m)


class _Man:
    """A figure of round-ended limbs, drawn in texels."""

    def __init__(self) -> None:
        self.im = Image.new("L", (SIZE * SS, SIZE * SS))
        self.d = ImageDraw.Draw(self.im)

    def dot(self, x: float, y: float, r: float) -> None:
        self.d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], fill=255)

    def limb(self, w: float, *pts: tuple[float, float]) -> None:
        for a, b in zip(pts, pts[1:]):
            self.d.line([a[0] * K, a[1] * K, b[0] * K, b[1] * K], fill=255, width=round(w * K))
        for p in pts:
            self.dot(*p, w / 2)

    def shape(self, r: float, *pts: tuple[float, float]) -> None:
        """A filled outline with its corners rounded by r."""
        self.d.polygon([(x * K, y * K) for x, y in pts], fill=255)
        self.limb(2 * r, *pts, pts[0])

    def onto(self, im: Image.Image) -> None:
        im.paste(Image.new("RGB", im.size, WHITE), (0, 0), self.im.resize((SIZE, SIZE), Image.LANCZOS))


def draw() -> Image.Image:
    im = Image.new("RGB", (SIZE, SIZE))
    _panel(im, RED, .5)
    _panel(im, GREEN, 16.0)
    _lamp(im, (4, 250, 252), 6.4, 22.6, 3.65)
    _lamp(im, (255, 200, 4), 16.1, 22.6, 3.65)
    _lamp(im, (252, 4, 4), 25.95, 22.6, 3.65)
    # as the game's own icon of the red man (the menu's, over the button): a big round head, a slim body, the arms held
    # a little away from it, feet turned out
    stand = _Man()
    stand.dot(8.5, 4.9, 1.45)
    stand.shape(.5, (7.6, 7.2), (9.4, 7.2), (9.4, 10.6), (7.6, 10.6))
    for side in (-1, 1):
        x = 8.5
        stand.limb(.92, (x + side * 1.1, 7.18), (x + side * 1.45, 7.45), (x + side * 2.42, 10.35))
        stand.shape(.18, (x + side * .42, 10.0), (x + side * 1.22, 10.0), (x + side * 1.22, 13.1), (x + side * 1.72, 13.5),
                    (x + side * 1.72, 13.68), (x + side * .42, 13.68))
    stand.onto(im)
    walk = _Man()
    walk.dot(23.3, 4.9, 1.45)
    walk.shape(.5, (22.8, 7.2), (24.2, 7.2), (24.5, 10.2), (23.3, 10.2))
    walk.limb(.92, (22.8, 7.2), (21.4, 8.7), (20.1, 9.0))
    walk.limb(.92, (24.3, 7.2), (25.5, 8.6), (26.5, 9.9))
    walk.limb(1.15, (23.35, 10.1), (22.6, 11.8), (21.25, 13.3))
    walk.limb(1.15, (24.4, 10.1), (25.3, 11.7), (26.0, 13.3))
    walk.onto(im)
    return im


def _row(args: tuple[bytes, int]) -> bytes:
    px, w = args
    out, made = b"", {}
    for bx in range(0, w, 4):
        block = tuple((*px[3 * (y * w + x):3 * (y * w + x) + 3], 255) for y in range(4) for x in range(bx, bx + 4))
        if block not in made:
            made[block] = encode_block(list(block))
        out += made[block]
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--preview", type=Path, help="only write the picture here, as a PNG")
    a = ap.parse_args(argv)
    im = draw()
    if a.preview:
        im.save(a.preview)
        return 0
    rows = []
    size = SIZE
    while size >= 4:
        level = im.resize((size, size), Image.BOX).tobytes()
        rows += [(level[3 * size * y:3 * size * (y + 4)], size) for y in range(0, size, 4)]
        size //= 2
    with ProcessPoolExecutor() as pool:
        data = b"".join(pool.map(_row, rows, chunksize=4))
    OUT.parent.mkdir(exist_ok=True)
    OUT.write_bytes(data)
    (OUT.parents[1] / "src" / "gpu_hd.c").touch()  # the build compiles it again: it looks at sources, not at this file
    print(f"{OUT}: {len(data)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
