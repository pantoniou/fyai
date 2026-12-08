#!/bin/bash
# SPDX-License-Identifier: MIT
# A configuration change during a session re-derives the display. The terminal
# answers while the session starts and stops when the user types, as a
# terminal does whose later reply the live display reads. The prompt keeps the
# wash it had: the variant of a conversation already rendered does not change
# under it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

COLORTERM=truecolor \
pty_run "$TEST_DIR/out" \
    "$FYAI_BIN" -k test-key --color on --theme ember:auto \
    --set display/theme_ground=terminal \
    --set display/markdown=true -m mock-model -i <<'PTY' 2>"$TEST_DIR/stderr" || true
rows: 30
cols: 100
timeout: 25
background: "rgb:ffff/ffff/ffff"
background_while_starting: true
steps:
  - type: "/config set display/tool_preview_lines 6|/config set display/work_columns 2"
  - wait-screen: work_columns
    timeout: session
  - frame: 2
PTY

if grep -a -q "invalid display.theme 'ember:\|needs a libfypalette" \
        "$TEST_DIR/out" "$TEST_DIR/stderr"; then
    skip "this build has no palette themes"
fi

# The screen before the command, and when it has reported.
cast_screen --at "step 1" > "$TEST_DIR/before.screen"
cast_screen --at "step 3" > "$TEST_DIR/after.screen"

"$PYTHON" - "$TEST_DIR/before.screen" "$TEST_DIR/after.screen" <<'PY' || \
    fail "the variant changed when the display was re-derived"
import re
import sys
from collections import Counter


def wash(path):
    """The ground of the most cells: the prompt block stands on it."""
    found = Counter()
    for line in open(path, encoding="utf-8"):
        if not line.startswith("S|"):
            continue
        spans = line.rstrip("\n").split("|", 2)[2]
        for lo, hi, style in re.findall(r"(\d+)-(\d+) (\S+)", spans):
            m = re.match(r"[^/]*/(#[0-9a-f]{6})/", style)
            if m:
                found[m.group(1)] += int(hi) - int(lo) + 1
    return found.most_common(1)[0][0] if found else None


# The command re-derives the display. The wash of the prompt is the same
# before and after it: the variant of the session does not change under a
# conversation already rendered.
before, after = wash(sys.argv[1]), wash(sys.argv[2])
if not before:
    raise SystemExit("no 24-bit ground was drawn")
if not after:
    raise SystemExit("no 24-bit ground was drawn after the re-derive")
if before != after:
    raise SystemExit("the wash went from %s to %s" % (before, after))
# The terminal is light, thus so is the wash of the theme.
r, g, b = (int(after[i:i + 2], 16) for i in (1, 3, 5))
if 0.2126 * r + 0.7152 * g + 0.0722 * b < 200:
    raise SystemExit("the ground %s is not light" % (after,))
PY

pass
