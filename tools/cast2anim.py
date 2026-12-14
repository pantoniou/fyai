#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render an asciicast v2 recording of fyai to an animated PNG or GIF.

Draws kitty graphics: images sent with a=T,U=1 are cut into tiles by the
placeholder cells (U+10EEEE, row and column diacritics, id in the foreground).
usage: cast2anim.py IN.cast OUT.(png|gif) [--fps N] [--gap SEC] [--font PATH]
       [--size PX] [--bg RRGGBB] [--fg RRGGBB] [--src DIR_OF_FYAI_SOURCE]
"""
import argparse
import base64
import io
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import pyte
from PIL import Image, ImageDraw, ImageFont

PLACEHOLDER = "\U0010EEEE"
PUA = 0xF0000  # a cell of the image box: PUA + row * 1024 + col
APC = re.compile(r"\x1b_G([^;\x1b]*)(?:;([^\x1b]*))?\x1b\\")
CELL = re.compile(PLACEHOLDER + r"([\u0300-\u036f\u0483-\u0489\u0591-\u05bd"
                  r"\u05bf\u05c1\u05c2\u05c4\u05c5\u05c7\u0610-\u0615"
                  r"\u064b-\u065e\u0670\u06d6-\u06dc\u06df-\u06e4\u06e7\u06e8"
                  r"\u06ea-\u06ed\u0711\u0730-\u074a\u07eb-\u07f3\u0816-\u0819"
                  r"\u081b-\u0823\u0825-\u0827\u0829-\u082d\u0859-\u085b"
                  r"\u08d4-\u08e1\u08e3-\u08ff\u0900-\u0903\u093c\u094d"
                  r"\u0951-\u0954\u0e47-\u0e4e\u1ab0-\u1abe\u1dc0-\u1dff"
                  r"\u20d0-\u20f0\u2cef-\u2cf1\u2de0-\u2dff\ua66f-\ua67d"
                  r"\ua6f0\ua6f1\ua8e0-\ua8f1\ufe20-\ufe2f"
                  r"\U00010a0f\U00010a38\U0001d165-\U0001d169"
                  r"\U0001d16d-\U0001d172\U0001d17b-\U0001d182"
                  r"\U0001d185-\U0001d18b\U0001d1aa-\U0001d1ad"
                  r"\U0001d242-\U0001d244]{0,2})")

ANSI = {
    "black": (0, 0, 0), "red": (205, 49, 49), "green": (13, 188, 121),
    "brown": (229, 229, 16), "yellow": (229, 229, 16), "blue": (36, 114, 200),
    "magenta": (188, 63, 188), "cyan": (17, 168, 205),
    "white": (229, 229, 229), "brightblack": (102, 102, 102),
    "brightred": (241, 76, 76), "brightgreen": (35, 209, 139),
    "brightbrown": (245, 245, 67), "brightyellow": (245, 245, 67),
    "brightblue": (59, 142, 234), "brightmagenta": (214, 112, 214),
    "brightcyan": (41, 184, 219), "brightwhite": (255, 255, 255),
}


def diacritics(src):
    text = (Path(src) / "src/front/fyai_gfx_diacritics.h").read_text()
    return {int(v, 16): i for i, v in
            enumerate(re.findall(r"0x([0-9A-Fa-f]{4,})", text))}


def rgb(hexs):
    hexs = hexs.lstrip("#")
    return tuple(int(hexs[i:i + 2], 16) for i in (0, 2, 4))


def colour(name, default):
    if name == "default":
        return default
    if name in ANSI:
        return ANSI[name]
    if re.fullmatch(r"[0-9a-fA-F]{6}", name):
        return rgb(name)
    return default


class Gfx:
    """Images by id, from the APC chunks of the stream."""

    def __init__(self):
        self.pending = {}
        self.images = {}
        self.boxes = {}
        self.cache = {}

    def command(self, ctrl, payload):
        keys = dict(k.split("=", 1) for k in ctrl.split(",") if "=" in k)
        ident = int(keys.get("i", self.pending.get("_id", 0)) or 0)
        if keys.get("a") == "d":
            return
        if "i" in keys:
            self.pending.setdefault(ident, [])
            self.pending["_id"] = ident
            self.boxes[ident] = (int(keys.get("c", 0)), int(keys.get("r", 0)))
        self.pending.setdefault(ident, []).append(payload or "")
        if keys.get("m", "0") == "0":
            data = base64.b64decode("".join(self.pending.pop(ident)))
            self.pending.pop("_id", None)
            try:
                self.images[ident] = Image.open(io.BytesIO(data)).convert("RGBA")
            except Exception as e:  # the image stays missing
                print("image %d: %s" % (ident, e), file=sys.stderr)
            self.cache = {k: v for k, v in self.cache.items() if k[0] != ident}

    def tile(self, ident, row, col, cw, ch):
        im = self.images.get(ident)
        if im is None:
            return None
        cols, rows = self.boxes.get(ident, (0, 0))
        if not cols or not rows:
            return None
        key = (ident, cw, ch)
        if key not in self.cache:
            self.cache[key] = im.resize((cols * cw, rows * ch), Image.LANCZOS)
        if row >= rows or col >= cols:
            return None
        return self.cache[key].crop((col * cw, row * ch, (col + 1) * cw,
                                     (row + 1) * ch))


def feed(gfx, marks, data):
    """Hand the graphics to @gfx; give back text for pyte."""
    for m in APC.finditer(data):
        gfx.command(m.group(1), m.group(2))
    data = APC.sub("", data)

    def cell(m):
        got = [marks.get(ord(c), 0) for c in m.group(1)]
        got += [0] * (2 - len(got))
        return chr(PUA + got[0] * 1024 + got[1])
    return CELL.sub(cell, data)


def draw(screen, gfx, fonts, size, bg, fg):
    cw, ch, font_px = size
    img = Image.new("RGB", (screen.columns * cw, screen.lines * ch), bg)
    d = ImageDraw.Draw(img)
    for y in range(screen.lines):
        row = screen.buffer[y]
        for x in range(screen.columns):
            c = row[x]
            f, b = colour(c.fg, fg), colour(c.bg, bg)
            if c.reverse:
                f, b = b, f
            px, py = x * cw, y * ch
            if b != bg:
                d.rectangle((px, py, px + cw - 1, py + ch - 1), fill=b)
            if not c.data or c.data == " ":
                continue
            o = ord(c.data[0])
            if o >= PUA:
                ident = int(c.fg, 16) if re.fullmatch(r"[0-9a-f]{6}", c.fg) \
                    else 0
                t = gfx.tile(ident, (o - PUA) >> 10, (o - PUA) & 1023, cw, ch)
                if t is not None:
                    img.paste(t, (px, py), t)
                continue
            if c.data in "▌":
                d.rectangle((px, py, px + cw // 2 - 1, py + ch - 1), fill=f)
                continue
            font = fonts[bool(c.bold)]
            d.text((px, py + (ch - font_px) // 2 - 2), c.data, font=font,
                   fill=f)
            if c.underscore:
                d.line((px, py + ch - 3, px + cw, py + ch - 3), fill=f)
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cast")
    ap.add_argument("out")
    ap.add_argument("--gap", type=float, default=1.0, help="longest idle, s")
    ap.add_argument("--fps", type=float, default=15.0)
    ap.add_argument("--size", type=int, default=16, help="font px")
    ap.add_argument("--font", default="/usr/share/fonts/truetype/dejavu/"
                    "DejaVuSansMono.ttf")
    ap.add_argument("--bold", default="/usr/share/fonts/truetype/dejavu/"
                    "DejaVuSansMono-Bold.ttf")
    ap.add_argument("--bg", default=None, help="default: the header, else ffffff")
    ap.add_argument("--fg", default=None, help="default: the header, else 131417")
    ap.add_argument("--src", default=str(Path(__file__).resolve()
                                         .parents[1]))
    a = ap.parse_args()

    lines = Path(a.cast).read_text(encoding="utf-8").splitlines()
    head = json.loads(lines[0])
    cols, rows = head["width"], head["height"]
    fonts = {False: ImageFont.truetype(a.font, a.size),
             True: ImageFont.truetype(a.bold, a.size)}
    cw = int(round(fonts[False].getlength("M")))
    ch = int(a.size * 1.25)
    size = (cw, ch, a.size)
    props = head.get("fyai", {})
    bg = rgb(a.bg or props.get("background", "ffffff"))
    fg = rgb(a.fg or props.get("foreground", "131417"))
    marks = diacritics(a.src)

    screen = pyte.Screen(cols, rows)
    stream = pyte.Stream(screen)
    gfx = Gfx()
    frames, times = [], []
    clock, last, step = 0.0, None, 1.0 / a.fps
    prev_t, dirty = 0.0, False

    def snap(t):
        img = draw(screen, gfx, fonts, size, bg, fg)
        if frames and img.tobytes() == frames[-1].tobytes():
            times[-1] = t
            return
        frames.append(img)
        times.append(t)

    for line in lines[1:]:
        t, kind, data = json.loads(line)
        if kind != "o":
            continue
        if dirty and t - prev_t >= step:
            snap(clock)
            dirty = False
        clock += min(t - prev_t, a.gap)
        prev_t = t
        stream.feed(feed(gfx, marks, data))
        dirty = True
        if "\x1b[?2026l" in data:
            snap(clock)
            dirty = False
    snap(clock + 1.0)

    # a frame lasts until the next one starts
    durs = [max(20, int((times[i + 1] - times[i]) * 1000))
            for i in range(len(frames) - 1)] + [1500]
    out = Path(a.out)
    print("%d frames, %dx%d" % (len(frames), *frames[0].size))
    if out.suffix == ".png":
        frames[0].save(out, save_all=True, append_images=frames[1:],
                       duration=durs, loop=0, format="PNG")
        return
    with tempfile.TemporaryDirectory() as tmp:
        lst = []
        for i, f in enumerate(frames):
            p = Path(tmp) / ("f%05d.png" % i)
            f.save(p)
            lst.append("file '%s'\nduration %.3f" % (p, durs[i] / 1000))
        lst.append("file '%s'" % (Path(tmp) / ("f%05d.png" % (len(frames) - 1))))
        (Path(tmp) / "l.txt").write_text("\n".join(lst))
        subprocess.run(
            ["ffmpeg", "-y", "-v", "error", "-f", "concat", "-safe", "0",
             "-i", str(Path(tmp) / "l.txt"), "-vf",
             "split[a][b];[a]palettegen=stats_mode=full[p];"
             "[b][p]paletteuse=dither=bayer:bayer_scale=3", "-loop", "0",
             str(out)], check=True)


main()
