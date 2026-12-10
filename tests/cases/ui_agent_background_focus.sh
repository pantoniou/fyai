#!/bin/bash
# SPDX-License-Identifier: MIT
# The tile of a background sub-agent that still works takes the keys on Ctrl-T,
# and Ctrl-] gives them back.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_background_slow.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
timeout: 40
steps:
  - type: start background work
  - wait: Started it.
    timeout: session
  - wait-screen: SLEEPING
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - write: "\x1d"
  - wait-gone: "Ctrl-] returns"
  - wait: Picked up the report.
    timeout: session
PTY
    fail "the background agent did not take the focus: $(tail -c 1500 "$TEST_DIR/pty.out")"
pass
