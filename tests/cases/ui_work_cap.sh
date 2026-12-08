#!/bin/bash
# SPDX-License-Identifier: MIT
# The cap row of the work pane accounts for the tiles while they are there.
#
# A terminal session opens a tile. With display/work_cap the pane draws its
# cap row above it: the height of the pane, the tiles, how many are shown,
# and the keys that move between them. Turned off, there is no cap.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start shell_session.json

pty_run "$TEST_DIR/cap.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/work_cap=true --set display/work_zoom_rows=half \
    --set tools=true --set api=chat-completions \
    --set shell/input_poll_ms=0 \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: drive the shell
  - wait-file: "${TEST_DIR}/served"
    equals: "6"
    timeout: session
  - wait-screen: done.
PTY

# The cap row accounted for the session tile and named the keys, as the screen
# showed them.
cast_grep "half · 1 tile · 1 shown"
cast_grep "^T focus"
if grep -a -q $'\x1b_fy' "$TEST_DIR/cap.out"; then
    fail "a layout marker reached the terminal"
fi

mock_stop 6

# The setting persists with the branch: turned off, the pane draws no cap. The
# session recaps the first run, which holds the same reply: the run waits for
# one more copy of it.
mock_start shell_session.json
pty_run "$TEST_DIR/nocap.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/work_cap=false \
    --set tools=true --set api=chat-completions \
    --set shell/input_poll_ms=0 \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: drive the shell
  - wait-file: "${TEST_DIR}/served"
    equals: "6"
    timeout: session
  - wait-screen: done.
PTY

# No cap row was ever on the screen.
cast_grep_not "^T focus"
cast_grep_not "1 shown"

mock_stop 6
pass
