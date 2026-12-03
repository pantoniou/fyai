#!/bin/bash
# SPDX-License-Identifier: MIT
# The list of markers of fyai cast play hides the screen behind it: a row
# with a marker is reverse to its end, as an empty row of the list is.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" - "$TEST_DIR/run.cast" <<'PY'
import json
import sys

with open(sys.argv[1], "w") as f:
    f.write(json.dumps({"version": 2, "width": 60, "height": 12}) + "\n")
    for event in ([0.01, "o", "\x1b[2J\x1b[Hthe screen"],
                  [0.1, "m", "turn: begin"],
                  [0.3, "m", "turn: end"]):
        f.write(json.dumps(event) + "\n")
PY

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" cast play "$TEST_DIR/run.cast" <<PTY ||
timeout: 30
ready: "\x1b[?1049h"
steps:
  - wait-screen: events
  - write: "e"
  - wait-screen: "turn: end"
  - checkpoint: $TEST_DIR/list.txt
  - write: "q"
  - write: "q"
PTY
    fail "the player did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"

"$PYTHON" - "$TEST_DIR/list.txt" <<'PY' ||
import re
import sys

rows, styles = [], {}
for line in open(sys.argv[1]):
    line = line.rstrip("\n")
    if line.startswith("R|"):
        rows.append(line[2:])
    elif line.startswith("S|"):
        _, row, runs = line.split("|", 2)
        styles[int(row)] = runs


def reverse_end(i):
    ends = [int(m.group(1)) for m in
            re.finditer(r"\d+-(\d+) \S*r", styles.get(i, ""))]
    return max(ends, default=-1)


marks = [i for i, r in enumerate(rows) if "turn:" in r]
blank = [i for i in styles if i not in marks and not rows[i].strip()]
if len(marks) != 2 or not blank:
    sys.exit("no list in the checkpoint")
want = reverse_end(blank[0])
for i in marks:
    if reverse_end(i) != want:
        sys.exit("row %d is reverse to column %d, not %d: %r"
                 % (i, reverse_end(i), want, styles.get(i)))
PY
    fail "the list of markers does not hide the screen"

pass
