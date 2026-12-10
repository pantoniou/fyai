#!/bin/bash
# SPDX-License-Identifier: MIT
# The user can give the keys to the tile of a running sub-agent: Ctrl-T moves
# the focus to it, and the agent then draws its prompt; Ctrl-] gives the keys
# back.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_progress.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true --set api=responses --set shell/timeout_ms=40000 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY' ||
timeout: 40
steps:
  - type: count in a sub-agent
  - wait: LINE-0
    timeout: session
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - write: "\x1d"
  - wait-gone: "Ctrl-] returns"
  - wait: Delegated and done.
    timeout: session
PTY
    fail "the sub-agent did not take the focus: $(tail -c 1500 "$TEST_DIR/pty.out")"
pass
