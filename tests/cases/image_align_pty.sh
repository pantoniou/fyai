#!/bin/bash
# SPDX-License-Identifier: MIT
# The theme says where an image stands in its line: ember centres it, the other
# themes leave it at the left. The first cell of each row of the image is
# measured, so the test sees the columns and not the bytes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/shot.png"
printf '# Title\n\n![one](shot.png)\n\nthe end\n' >"$TEST_DIR/page.md"
printf 'display:\n  markdown: true\n' >"$TEST_DIR/render.yaml"

# first_cell THEME: the column of the first cell of the first image row, and
# the column where the text of the paragraph after it starts.
first_cell() {
    pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --theme "$1" \
        --config "$TEST_DIR/render.yaml" render "$TEST_DIR/page.md" <<'PTY'
rows: 100
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "the end"
exit:
  send: false
steps:
  - wait: the end
PTY
    "$PYTHON" -I - "$TEST_DIR/pty.out" <<'PYX'
import re, sys
data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
data = re.sub(r"\x1b_G[^\x1b]*\x1b\\", "", data)
data = re.sub(r"\x1b\[[0-9;:?]*[A-Za-z]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)", "", data)
P = "\U0010EEEE"
rows = [l for l in data.splitlines() if P in l]
if len(rows) != 20:
    raise SystemExit("%d image rows, want 20" % len(rows))
lead = {len(l) - len(l.lstrip(" ")) for l in rows}
if len(lead) != 1:
    raise SystemExit("the rows of the image do not line up: %r" % lead)
text = next(l for l in data.splitlines() if l.strip() == "the end")
print(lead.pop(), len(text) - len(text.lstrip(" ")))
PYX
}

read ember_col margin <<<"$(first_cell ember:dark)"
read left_col margin2 <<<"$(first_cell catppuccin:dark)"

# The image is 54 columns wide in a line of 100, after a margin of $margin2.
want=$(( left_col + (100 - left_col - 54) / 2 ))
[ "$left_col" -eq "$margin2" ] || fail "catppuccin: the image starts at $left_col, the text at $margin2"
[ "$ember_col" -eq "$want" ] || fail "ember: the image starts at $ember_col, want $want"
[ "$ember_col" -gt "$left_col" ] || fail "ember does not centre the image"

pass
