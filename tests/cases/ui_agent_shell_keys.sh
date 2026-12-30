#!/bin/bash
# SPDX-License-Identifier: MIT
# A shell that a sub-agent opens is a place of its own for Ctrl-T, after the
# sub-agent. The keys go to its program, as to a shell of the session.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_shell_keys.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set "display/tool_display=${TOOL_DISPLAY:-inline}" \
    --set tools=true --set api=responses --set shell/timeout_ms=40000 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<PTY ||
timeout: 40
steps:
  - type: delegate a shell
  - wait-screen: READY
    timeout: session
  - write: "\x14"
  - wait-screen: "builder ❯"
  - write: "\x14"
  - wait-gone: "builder ❯"
  - wait-screen: "Ctrl-] returns"
  - write: "typed-in-shell\r"
  - wait-screen: "got:typed-in-shell"
  - write: "\x1d"
  - wait-gone: "Ctrl-] returns"
  - touch: $TEST_DIR/release
  - wait-screen: Delegated and done.
    timeout: session
PTY
    fail "the shell of the sub-agent took no keys: $(tail -c 1500 "$TEST_DIR/pty.out")"
pass
