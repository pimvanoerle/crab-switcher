#!/usr/bin/env python3
"""Render the crab sprites in firmware/main/crab_sprites.h to a PNG.

    python tools/preview_crab.py [out.png]

Needs Pillow. Checks that every row has the declared width.
"""
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw

HEADER = Path(__file__).resolve().parent.parent / "firmware/main/crab_sprites.h"
COLOURS = {
    "o": (217, 119, 87),
    "d": (160, 75, 50),
    "w": (255, 255, 255),
    "k": (20, 20, 20),
}
BACKGROUNDS = [(30, 30, 36), (20, 45, 80), (120, 50, 20)]
SCALE = 8


def load():
    text = HEADER.read_text()
    w = int(re.search(r"#define CRAB_W (\d+)", text).group(1))
    h = int(re.search(r"#define CRAB_H (\d+)", text).group(1))
    sprites = {}
    for name, body in re.findall(r"(CRAB_\w+)\[CRAB_H\] = \{(.*?)\};", text, re.S):
        rows = re.findall(r'"([^"]*)"', body)
        for i, row in enumerate(rows):
            if len(row) != w:
                sys.exit(f"{name} row {i}: {len(row)} wide, expected {w}: {row!r}")
        if len(rows) != h:
            sys.exit(f"{name}: {len(rows)} rows, expected {h}")
        sprites[name] = rows
    return w, h, sprites


def main():
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "crabs.png")
    w, h, sprites = load()
    pad = 2
    cell_w, cell_h = (w + 2 * pad) * SCALE, (h + 2 * pad) * SCALE
    img = Image.new("RGB", (cell_w * len(sprites), cell_h * len(BACKGROUNDS)))
    draw = ImageDraw.Draw(img)
    for col, rows in enumerate(sprites.values()):
        for r, bg in enumerate(BACKGROUNDS):
            x0, y0 = col * cell_w, r * cell_h
            draw.rectangle([x0, y0, x0 + cell_w - 1, y0 + cell_h - 1], fill=bg)
            for y, row in enumerate(rows):
                for x, ch in enumerate(row):
                    if ch in COLOURS:
                        px, py = x0 + (x + pad) * SCALE, y0 + (y + pad) * SCALE
                        draw.rectangle([px, py, px + SCALE - 1, py + SCALE - 1], fill=COLOURS[ch])
    img.save(out)
    print(f"{out}: {', '.join(sprites)}")


if __name__ == "__main__":
    main()
