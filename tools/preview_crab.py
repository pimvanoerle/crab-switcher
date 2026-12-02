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
    "w": (255, 255, 255),
    "k": (20, 20, 20),
    "y": (255, 205, 40),
    "a": (255, 255, 255),
}
# (shell, shell shadow, headgear sprite name or None) per agent
AGENTS = {
    "claude": ((217, 119, 87), (160, 75, 50), None),
    "codex": ((120, 130, 240), (70, 76, 165), "ACC_CODEX"),
    "devin": ((52, 178, 116), (30, 115, 74), "ACC_DEVIN"),
}
BACKGROUNDS = [(30, 30, 36), (20, 45, 80), (120, 50, 20)]
SCALE = 8


def load():
    text = HEADER.read_text()
    w = int(re.search(r"#define CRAB_W (\d+)", text).group(1))
    h = int(re.search(r"#define CRAB_H (\d+)", text).group(1))
    sprites = {}
    for name, body in re.findall(r"((?:CRAB|ACC)_\w+)\[(?:CRAB|ACC)_H\] = \{(.*?)\};", text, re.S):
        rows = re.findall(r'"([^"]*)"', body)
        for i, row in enumerate(rows):
            if len(row) != w:
                sys.exit(f"{name} row {i}: {len(row)} wide, expected {w}: {row!r}")
        if len(rows) != (h if name.startswith("CRAB") else 4):
            sys.exit(f"{name}: unexpected number of rows ({len(rows)})")
        sprites[name] = rows
    return w, h, sprites


def main():
    out = Path(sys.argv[1] if len(sys.argv) > 1 else "crabs.png")
    w, h, sprites = load()
    poses = {k: v for k, v in sprites.items() if k.startswith("CRAB")}
    pad = 2
    cell_w, cell_h = (w + 2 * pad) * SCALE, (h + 2 * pad) * SCALE
    img = Image.new("RGB", (cell_w * len(poses), cell_h * len(BACKGROUNDS) * len(AGENTS)))
    draw = ImageDraw.Draw(img)
    for a, (shell, dark, acc) in enumerate(AGENTS.values()):
        palette = {**COLOURS, "o": shell, "d": dark}
        for col, rows in enumerate(poses.values()):
            for r, bg in enumerate(BACKGROUNDS):
                x0, y0 = col * cell_w, (a * len(BACKGROUNDS) + r) * cell_h
                draw.rectangle([x0, y0, x0 + cell_w - 1, y0 + cell_h - 1], fill=bg)
                for layer in (rows, sprites[acc] if acc else []):
                    for y, row in enumerate(layer):
                        for x, ch in enumerate(row):
                            if ch in palette:
                                px, py = x0 + (x + pad) * SCALE, y0 + (y + pad) * SCALE
                                draw.rectangle([px, py, px + SCALE - 1, py + SCALE - 1], fill=palette[ch])
    img.save(out)
    print(f"{out}: {', '.join(poses)} x {', '.join(AGENTS)}")


if __name__ == "__main__":
    main()
