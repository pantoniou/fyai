#!/bin/bash
# SPDX-License-Identifier: MIT
# Escape at the prompt that addresses a sub-agent interrupts the turn of the
# sub-agent: its command never ends by itself, yet the session goes on.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_focus_interrupt.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set "display/tool_display=${TOOL_DISPLAY:-inline}" \
    --set tools=true --set api=responses --set shell/timeout_ms=40000 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<PTY ||
timeout: 40
steps:
  - type: count in a sub-agent
  - wait-screen: LINE-4
    timeout: session
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - write: "\x1b"
  - wait-screen: Delegated and done.
    timeout: session
PTY
    fail "the sub-agent was not interrupted: $(tail -c 1500 "$TEST_DIR/pty.out")"
mock_stop 3
pass
