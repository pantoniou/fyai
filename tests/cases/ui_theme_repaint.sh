#!/bin/bash
# SPDX-License-Identifier: MIT
# /theme paints the rows of the transcript that are on the screen again with
# the new theme, not only the rows that come after it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_mermaid_block.json
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme ember:dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set display/command_output=transcript --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY ||
background: rgb:1e1e/1e1e/2e2e
steps:
  - type: draw the flow
  - wait-screen: peek
    timeout: session
  - wait-screen: "❯"
  - checkpoint: $TEST_DIR/before.txt
  - type: /theme catppuccin:dark
  - wait-screen: "catppuccin:dark"
  - frame: 2
  - checkpoint: $TEST_DIR/after.txt
PTY
    fail "the session did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"
mock_stop 1

# The style runs of the row that holds the heading, before and after.
"$PYTHON" - "$TEST_DIR/before.txt" "$TEST_DIR/after.txt" <<'PY' ||
import sys

def heading_style(path):
    rows, styles = {}, {}
    for line in open(path):
        line = line.rstrip("\n")
        if line.startswith("R|"):
            rows[len(rows)] = line[2:]
        elif line.startswith("S|"):
            _, row, runs = line.split("|", 2)
            styles[int(row)] = runs
    for i, text in rows.items():
        if text.strip() == "Flow":
            return styles.get(i, "")
    sys.exit("no heading row in " + path)

before, after = (heading_style(p) for p in sys.argv[1:3])
if before == after:
    sys.exit("the heading kept the style of the old theme: " + before)
PY
    fail "the transcript was not painted again"

pass
