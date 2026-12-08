#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify stored tool-exchange repaint with preview limits and ordering.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ui_resize_repaint_tools.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set tools=true --set approval=never --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
rows: 40
cols: 100
timeout: 60
wait_timeout: 20
steps:
  - type: turn 1 please
  - wait-screen: Turn 1 answered.
    timeout: session
  - type: turn 2 please
  - wait-screen: Turn 2 answered.
  - type: turn 3 please
  - wait-screen: Turn 3 answered.
  - resize: 72
  - frame: 2
  - wait-screen: Turn 3 answered.
PTY

# The screen after the width change holds the exchanges, each in order, and
# the tool bodies stay within the preview.
cast_screen --at "step 9" --text > "$TEST_DIR/final.txt"
"$PYTHON" - "$TEST_DIR/final.txt" <<'EOF' || fail "the repaint dropped the tool exchanges"
import sys

plain = open(sys.argv[1], encoding="utf-8").read()
# Require question, tool output, and answer order for each exchange.
order = ["turn 2 please", "T2-LINE-1", "Turn 2 answered.",
         "turn 3 please", "T3-LINE-1", "Turn 3 answered."]
at = 0
for needle in order:
    found = plain.find(needle, at)
    if found < 0:
        raise SystemExit("the repaint lost or reordered the transcript: %r" % needle)
    at = found + len(needle)

# Reject output beyond the configured tool preview.
if "T2-LINE-30" in plain:
    raise SystemExit("the replayed tool body was not bounded")
EOF

pass
