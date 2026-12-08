#!/bin/bash
# SPDX-License-Identifier: MIT
# The default display/focus_bg is the focus wash of the palette theme. What
# holds the keys stands on it on a light terminal and a dark one alike, and
# not on reverse video, which turns text of a colour into a ground of that
# colour.
set -eu
. "$(dirname "$0")/../harness.sh"

CAPTURES=$(mktemp -d)
fyai_test_on_exit 'rm -rf "$CAPTURES"'

# A bang shell takes the keys as it opens, so the ground is asked for
# without any key having to be pressed.
run_on()
{
    name=$1
    background=$2
    fyai_test_setup
    export background
    COLORTERM=truecolor \
    pty_run "$TEST_DIR/$name.out" \
        "$FYAI_BIN" -k test-key --color on --theme ember:auto \
        --set display/markdown=true -m mock-model -i <<'PTY' 2>"$TEST_DIR/stderr" || true
rows: 30
cols: 100
timeout: 25
background: "${background}"
steps:
  - type: "!sh -c 'printf WASHED; sleep 3'"
  - wait: WASHED
    timeout: session
  - wait-screen: "Ctrl-] returns to the prompt"
  - write: "\x1d"
  - wait-gone: "Ctrl-] returns to the prompt"
PTY
    if grep -a -q "invalid display.theme 'ember:\|needs a libfypalette" \
            "$TEST_DIR/$name.out" "$TEST_DIR/stderr"; then
        skip "this build has no palette themes"
    fi
    # The screen while the tile holds the keys, as cells with their grounds.
    cast_screen --at "step 4" > "$CAPTURES/$name.screen"
    cp "$TEST_DIR/$name.out" "$CAPTURES/$name.out"
}

run_on light rgb:ffff/ffff/ffff
run_on dark rgb:1e1e/1e1e/2e2e

"$PYTHON" - "$CAPTURES/light.out" "$CAPTURES/dark.out" <<'PY' || \
    fail "what holds the keys does not stand on the focus wash"
import re
import sys
from collections import Counter


def grounds(path):
    """The cells of the screen at the point, counted by their ground."""
    found = Counter()
    for line in open(path[:-4] + ".screen", encoding="utf-8"):
        if not line.startswith("S|"):
            continue
        spans = line.rstrip("\n").split("|", 2)[2]
        for lo, hi, style in re.findall(r"(\d+)-(\d+) (\S+)", spans):
            m = re.match(r"[^/]*/(#[0-9a-f]{6})/", style)
            if m:
                found[m.group(1)] += int(hi) - int(lo) + 1
    return found, open(path, "rb").read()


def luma(rgb):
    r, g, b = (int(rgb[i:i + 2], 16) for i in (1, 3, 5))
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


problems = []
for path, light in ((sys.argv[1], True), (sys.argv[2], False)):
    found, data = grounds(path)
    if not found:
        problems.append("%s: no 24-bit ground was drawn" % path)
        continue
    # The wash is the ground of the prompt that holds the keys: whole rows of
    # it. A card of the transcript is a few cells.
    wash, cells = found.most_common(1)[0]
    if cells < 100:
        problems.append("%s: no ground covers what holds the keys (%s: %d)"
                        % (path, wash, cells))
    if light and luma(wash) < 200:
        problems.append("%s: the ground %s is not light" % (path, wash))
    # The wash over the ground of the terminal is a little lighter than the
    # one over the ground of the theme, and both are dark.
    if not light and luma(wash) > 80:
        problems.append("%s: the ground %s is not dark" % (path, wash))
    # Reverse video is the ground without a wash.
    reversed_runs = data.count(b"\x1b[7m")
    if reversed_runs >= 10:
        problems.append("%s: focus is drawn in reverse video (%d runs)"
                        % (path, reversed_runs))
if problems:
    raise SystemExit("\n".join(problems))
PY

pass
