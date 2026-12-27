#!/usr/bin/env python3
"""Pixel art of the game's own size: a tile is 64 pixels wide, colours come from the game palette.

Every sprite of the mod is drawn at 1x like the vanilla ones; the files for the zooms 2x and 4x are the same pixels
enlarged, so the mod does not look finer than the base graphics around it.

    python mod-sprites/metro_pixels.py name [name ...]   redo the 1x, 2x, 4x files of game/<name> from its 4x file
"""
import os
import re
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))


def load_palette():
    text = open(os.path.join(HERE, "..", "src", "table", "palettes.h"), encoding="utf-8").read()
    text = text[text.index("_palette = {"):]
    text = text[:text.index("};")]
    rgb = [tuple(map(int, m)) for m in re.findall(r"M\(\s*(\d+),\s*(\d+),\s*(\d+)\)", text)]
    return np.array(rgb, float)


def _lab(rgb):
    c = np.asarray(rgb, float) / 255
    c = np.where(c > .04045, ((c + .055) / 1.055) ** 2.4, c / 12.92)
    m = c @ np.array([[.4124, .2126, .0193], [.3576, .7152, .1192], [.1805, .0722, .9505]]) / [.9505, 1, 1.089]
    f = np.where(m > .008856, np.cbrt(m), 7.787 * m + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


PALETTE = load_palette()
assert len(PALETTE) in (255, 256), len(PALETTE)
_OFF = len(PALETTE) - 256                                    # Index 0 is written differently.
USABLE = PALETTE[1 + _OFF:215 + _OFF]                         # No pink, no animated colours.
_PLAB = _lab(USABLE)


def quantize(rgb):
    """Nearest colours of the game palette."""
    lab = _lab(rgb)
    d = ((lab[..., None, :] - _PLAB) ** 2).sum(-1)
    return USABLE[d.argmin(-1)].astype(np.uint8)


def enlarge(img):
    """The same pixels for the zooms 1x, 2x and 4x."""
    return {z: np.repeat(np.repeat(img, z, 0), z, 1) for z in (1, 2, 4)}


def shrink(img, f):
    """Average f x f pixels, transparent ones left out; hard edges."""
    h, w = img.shape[0] // f * f, img.shape[1] // f * f
    a = (img[:h, :w, 3] > 127).astype(float).reshape(h // f, f, w // f, f)
    c = img[:h, :w, :3].astype(float).reshape(h // f, f, w // f, f, 3)
    n = a.sum((1, 3))
    return (c * a[..., None]).sum((1, 3)) / np.maximum(n, 1)[..., None], n >= f * f / 2


def pixelize(img4, contrast=1.15):
    """RGBA picture at 4x -> pictures of all zooms in the pixels of the game."""
    rgb, solid = shrink(img4, 4)
    rgb = np.clip((rgb - 128) * contrast + 128, 0, 255)
    out = np.zeros(solid.shape + (4,), np.uint8)
    out[..., :3] = quantize(rgb)
    out[..., 3] = 255
    out[~solid] = 0
    return enlarge(out)


def pad4(img, anchor="building"):
    """Pad a 4x picture so that its sides divide by 4; the bottom middle stays."""
    h, w = img.shape[:2]
    top = -h % 4
    side = -w % 8
    return np.pad(img, ((top, 0), (side // 2, side - side // 2), (0, 0)))


def main():
    for name in sys.argv[1:]:
        base = os.path.join(HERE, "game", *name.split("/"))
        img = np.array(Image.open(base + "_4x.png").convert("RGBA"))
        for z, im in pixelize(pad4(img)).items():
            Image.fromarray(im, "RGBA").save(f"{base}_{z}x.png")
        print(name)


if __name__ == "__main__":
    main()
