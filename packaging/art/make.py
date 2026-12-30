#!/usr/bin/env python3
"""Makes the icons from icon.png and icon-small.png, and the installer pictures in their colors.
The two .png files are icon.svg and icon-small.svg drawn 1024 pixels wide. Needs Pillow, numpy and the Inter font.
usage: make.py [folder with the Inter .otf files]"""
import pathlib
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

here = pathlib.Path(__file__).parent
fonts = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/opentype/inter")
icon = Image.open(here / "icon.png").convert("RGBA")
bold = Image.open(here / "icon-small.png").convert("RGBA")       # fewer and thicker shapes, for tiny sizes


def scaled(n):
    return (bold if n <= 48 else icon).resize((n, n), Image.LANCZOS)


ORANGE = (240, 122, 38)       # the orange of the icon, a little lighter so that words are easy to read
BLACK = (13, 11, 18)


def rays(w, h, x0, y0, step, level):
    """Rays like the ones in the icon, around a point outside the picture, going dark on the way up."""
    s = 3                                                                                        # drawn larger, for smooth edges
    y, x = np.mgrid[0:h * s, 0:w * s].astype(np.float32) / s
    turn = np.degrees(np.arctan2(y - y0, x - x0)) / step
    ray = (np.abs(turn - np.round(turn)) < 0.24)[..., None]
    colors = np.array([(194, 80, 14), (90, 13, 22), (10, 74, 85), (90, 13, 22)], np.float32)[np.round(turn).astype(int) % 4]
    light = (level * np.clip((y / h - 0.2) / 0.5, 0.0, 1.0))[..., None]
    page = np.array(BLACK) + ray * (colors - np.array(BLACK)) * light
    page = page.reshape(h, s, w, s, 3).mean((1, 3))
    page += np.random.default_rng(1).uniform(-0.5, 0.5, page.shape)                              # no visible steps
    return Image.fromarray((np.clip(page, 0, 255) + 0.5).astype(np.uint8))


# Windows: program icon
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
icons = [scaled(n) for n in sizes]
icons[-1].save(here / "icon.ico", sizes=[(n, n) for n in sizes], append_images=icons[:-1])

# Windows: tall picture on the first and last page, drawn at twice its size
w, h = 328, 628
page = rays(w, h, -60, 700, 8, 1.0)
draw = ImageDraw.Draw(page)
draw.text((30, 80), "Thorium", font=ImageFont.truetype(str(fonts / "InterDisplay-Bold.otf"), 62), fill=(245, 248, 245), anchor="lm")
draw.text((32, 132), "Vintage lenses and filters", font=ImageFont.truetype(str(fonts / "Inter-Medium.otf"), 21), fill=ORANGE, anchor="lm")
page.save(here / "welcome.bmp")

# Mac: fills the installer window, behind the list of steps and the text
w, h = 1240, 836
page = rays(w, h, -90, 900, 7, 0.75)
shade = Image.new("L", (w, 1))
shade.putdata([int(255 * min(1.0, max(0.0, 1.35 - x / 330))) for x in range(w)])         # colors only under the steps
down = np.clip((np.arange(h) / h - 0.5) / 0.3, 0, 1)[:, None] * 0.8 + 0.2                 # and faint behind their words
shade = Image.fromarray((np.asarray(shade.resize((w, h))) * down).astype(np.uint8))
page = Image.composite(page, Image.new("RGB", (w, h), BLACK), shade)
page.save(here / "background.png", dpi=(144, 144))

# shown by editors that support plugin icons
scaled(256).save(here / "plugin.png")
