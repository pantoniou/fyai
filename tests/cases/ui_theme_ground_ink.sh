#!/bin/bash
# SPDX-License-Identifier: MIT
# With display/theme_ground=theme, a fullscreen page paints the ground of the
# theme and writes text that has no colour of its own in the ink of the theme.
# A light theme on a dark terminal keeps its text readable: a label of a
# diagram is not in the foreground of the terminal.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_mermaid_block.json
# The ink of the theme goes with its ground from 256 colours; the terminal of
# the case says what it has, as ui_focus_wash does.
COLORTERM=truecolor \
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme ember:light \
    --set display/theme_ground=theme --set display/screen=fullscreen \
    --set display/markdown=true --set display/stream=false \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY ||
background: rgb:1e1e/1e1e/2e2e
steps:
  - type: draw the flow
  - wait-screen: peek
    timeout: session
  - wait-screen: "❯"
  - checkpoint: $TEST_DIR/screen.txt
PTY
    fail "the session did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"
mock_stop 1

# The style run under the first letter of the label.
"$PYTHON" - "$TEST_DIR/screen.txt" <<'PY' ||
import sys

rows, styles = [], {}
for line in open(sys.argv[1]):
    line = line.rstrip("\n")
    if line.startswith("R|"):
        rows.append(line[2:])
    elif line.startswith("S|"):
        _, row, runs = line.split("|", 2)
        styles[int(row)] = runs.split()
for i, text in enumerate(rows):
    col = text.find("peek")
    if col < 0:
        continue
    runs = styles.get(i, [])
    for span, style in zip(runs[0::2], runs[1::2]):
        start, end = (int(x) for x in span.split("-"))
        if start <= col <= end:
            if style.split("/")[0] == "d":
                sys.exit("the label is in the terminal foreground: "
                         + " ".join(runs))
            sys.exit(0)
    sys.exit("no style run under the label: " + " ".join(runs))
sys.exit("no label on the screen")
PY
    fail "text with no colour of its own is not in the ink of the theme"

pass
