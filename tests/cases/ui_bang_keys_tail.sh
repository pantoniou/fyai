#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that focus-key handling returns the input-frame suffix.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# Send Ctrl-] and /status in one input frame.
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true -m mock-model -i <<'PTY'
timeout: 20
snapshot: "${TEST_DIR}/tail.out"
steps:
  - type: "!sh -c 'printf ZOOMED; sleep 5'"
  - wait: ZOOMED
    timeout: session
  - wait-screen: "Ctrl-]"
  - write: "\x1d/status\n"
  - wait-screen: "● status"
PTY

# The line typed after the key ran: its status reached the screen.
cast_grep "● status" ||
    fail "the line typed with the focus key was lost"

pass
