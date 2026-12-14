#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the image cells of a terminal capture.

The id of an image is the foreground colour of its placeholder cells, so a
cell that is written with another colour draws no image. This follows the SGR
state over the whole capture, as a terminal does, and checks each cell that is
written. A search for the bytes of a colour does not: a later frame can write
the same cells with the colour lost.
"""
import os
import re
import sys
import unicodedata

PLACEHOLDER = "\U0010EEEE"
TOKEN = re.compile(
    r"\x1b\[([0-9;:]*)m"			# SGR
    r"|\x1b_G([^;\x1b]*)(?:;[^\x1b]*)?\x1b\\"	# graphics command
    r"|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)"	# OSC
    r"|\x1bP[^\x1b]*\x1b\\"			# DCS
    r"|\x1b\[[?<>=0-9;:$]*[ -/]*[@-~]"		# other CSI
    r"|\x1b[@-_]"
    r"|" + PLACEHOLDER)


def diacritics():
    """Load valid kitty row/column diacritic code points from source."""
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "..", "src", "front",
                           "fyai_gfx_diacritics.h")) as f:
        return [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4,})", f.read())]


def marks_of(data, at):
    """Return combining mark code points immediately following index @at."""
    end = at
    while end < len(data) and unicodedata.category(data[end]) in ("Mn", "Me"):
        end += 1
    return [ord(c) for c in data[at:end]]


def apply_sgr(params, fg):
    """The foreground after the SGR of @params, from @fg."""
    values = [int(v or 0) for v in re.split("[;:]", params)]
    i = 0
    while i < len(values):
        v = values[i]
        if v in (38, 48, 58):
            # A terminal takes the whole colour, whichever layer it is.
            size = 5 if values[i + 1:i + 2] == [2] else 3
            if v == 38:
                fg = tuple(values[i + 1:i + size])
            i += size
            continue
        if v in (0, 39):
            fg = None
        elif 30 <= v <= 37 or 90 <= v <= 97:
            fg = (v,)
        i += 1
    return fg


def scan(data):
    """The images sent, as id to (cols, rows), and the cells by id."""
    images, cells, fg = {}, {}, None
    marks = diacritics()
    for m in TOKEN.finditer(data):
        if m.group(1) is not None:
            fg = apply_sgr(m.group(1), fg)
        elif m.group(2) is not None:
            keys = dict(k.split("=", 1) for k in m.group(2).split(",")
                        if "=" in k)
            if keys.get("a") == "T":
                images[int(keys["i"])] = (int(keys["c"]), int(keys["r"]))
        elif m.group(0) == PLACEHOLDER:
            if not fg or len(fg) != 4 or fg[0] != 2:
                raise SystemExit("a cell is written with no image id")
            ident = fg[1] << 16 | fg[2] << 8 | fg[3]
            if ident not in images:
                raise SystemExit("a cell names image %d, never sent" % ident)
            cells[ident] = cells.get(ident, 0) + 1
            # Each placeholder cell must carry U+10EEEE followed directly by
            # two valid row/column diacritics in a single grapheme cluster.
            got = marks_of(data, m.end())
            if len(got) != 2 or got[0] not in marks or got[1] not in marks:
                raise SystemExit("image %d cell has invalid diacritics %r" %
                                 (ident, [hex(v) for v in got]))
    return images, cells


def check(path):
    """Scan the capture at @path: each image sent fills at least one box."""
    with open(path, "rb") as f:
        data = f.read().decode("utf-8", "replace")
    images, cells = scan(data)
    for ident, (cols, rows) in images.items():
        got = cells.get(ident, 0)
        if got < cols * rows:
            raise SystemExit("image %d: %d cells for a box of %dx%d" %
                             (ident, got, cols, rows))
    return data, images, cells


if __name__ == "__main__":
    for ident, box in check(sys.argv[1])[1].items():
        print(ident, "%dx%d" % box)
