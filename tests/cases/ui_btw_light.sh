#!/bin/bash
# SPDX-License-Identifier: MIT
# The tile of a side question holds the keys. On a light terminal it still
# shows the rows of this client: its task is on a light card.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start btw_midturn.json

COLORTERM=truecolor \
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme ember:auto \
    --set display/markdown=true --set display/stream=false \
    --set api=responses --set "api_url=$MOCK_URL/v1/responses" \
    -m mock-model -i <<PTY ||
background: rgb:ffff/ffff/ffff
wait_timeout: 10
steps:
  - wait-screen: "❯"
  - type: main question
  - wait-screen: main question
  - write: "/btw side question\n"
  - wait-screen: Esc closes
    timeout: session
  - wait-gone: side question
  - write: "\e[5~\e[5~\e[5~"
  - wait-screen: side question
  - checkpoint: $TEST_DIR/screen.txt
  - write: "\e"
  - wait-gone: SIDE-START
  - touch: $TEST_DIR/release-main
  - wait-screen: MAIN-ANSWER
PTY
    fail "the side question did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"

"$PYTHON" -I - "$TEST_DIR/screen.txt" <<'PY' ||
import sys

rows, styles = [], {}
for line in open(sys.argv[1]):
    line = line.rstrip("\n")
    if line.startswith("R|"):
        rows.append(line[2:])
    elif line.startswith("S|"):
        _, row, runs = line.split("|", 2)
        styles[int(row)] = runs.split()
for i, row in enumerate(rows):
    col = row.find("side question")
    if col < 0:
        continue
    runs = styles.get(i, [])
    for span, style in zip(runs[0::2], runs[1::2]):
        start, end = (int(x) for x in span.split("-"))
        if start <= col <= end:
            ground = style.split("/")[1]
            if not ground.startswith("#"):
                sys.exit("the task has no card: " + ground)
            r, g, b = (int(ground[k:k + 2], 16) for k in (1, 3, 5))
            if 299 * r + 587 * g + 114 * b < 128000:
                sys.exit("the card of the task is " + ground)
            sys.exit(0)
sys.exit("the task of the side question is not on the screen")
PY
    fail "the side question does not draw for the terminal"
mock_stop 2
pass
