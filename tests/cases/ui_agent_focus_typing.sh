#!/bin/bash
# SPDX-License-Identifier: MIT
# What the user types at a focused sub-agent shows: its block in the transcript
# then has the screen on which the agent draws its prompt, and Ctrl-] gives
# the block its own rows again.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_focus_typing.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen --set display/tool_display=inline \
    --set tools=true --set api=responses --set shell/timeout_ms=40000 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<PTY ||
timeout: 40
steps:
  - type: count in a sub-agent
  - wait-screen: LINE-4
    timeout: session
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - write: "typed-at-agent"
  - wait-screen: typed-at-agent
  - write: "\x1d"
  - wait-gone: typed-at-agent
  - touch: $TEST_DIR/release
  - wait-screen: Delegated and done.
    timeout: session
PTY
    fail "the typed text did not show: $(tail -c 1500 "$TEST_DIR/pty.out")"
mock_stop 4
pass
