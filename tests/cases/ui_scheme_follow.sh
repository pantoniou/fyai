#!/bin/bash
# SPDX-License-Identifier: MIT
# A terminal that reports a change of colour scheme (mode 2031) makes an auto
# theme follow it: the rows on the screen are painted again in the new variant.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_mermaid_block.json
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme ember:auto \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set display/command_output=transcript --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY ||
background: rgb:1e1e/1e1e/2e2e
scheme_reports: true
steps:
  - type: draw the flow
  - wait-screen: peek
    timeout: session
  - wait-screen: "❯"
  - checkpoint: $TEST_DIR/before.txt
  - wait-raw: "?2031h"
  - write: "\x1b[?997;2n"
  - frame: 3
  - checkpoint: $TEST_DIR/after.txt
PTY
    fail "the session did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"
mock_stop 1

"$PYTHON" -I - "$TEST_DIR/before.txt" "$TEST_DIR/after.txt" <<'PY' ||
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
    sys.exit("the heading kept the style of the old scheme: " + before)
PY
    fail "the theme did not follow the scheme report"

pass
