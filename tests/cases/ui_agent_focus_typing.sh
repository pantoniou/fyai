#!/bin/bash
# SPDX-License-Identifier: MIT
# The prompt addresses a focused sub-agent: it names the agent, what the user
# types shows at it, and Ctrl-] gives the user the line of their own again.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_focus_typing.json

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
  - write: "my-own-draft"
  - wait-screen: my-own-draft
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - wait-gone: my-own-draft
  - write: "typed-at-agent"
  - wait-screen: "counter \u276f typed-at-agent"
  - wait-gone: "agent:counter \u276f"
  - write: "\x1d"
  - wait-screen: my-own-draft
  - wait-gone: typed-at-agent
  - write: "\x15"
  - write: "\x14"
  - wait-screen: "Ctrl-] returns"
  - write: "also-count-twice"
  - wait-screen: also-count-twice
  - write: "\r"
  - wait-gone: also-count-twice
  - write: "\x1d"
  - touch: $TEST_DIR/release
  - wait-screen: Delegated and done.
    timeout: session
PTY
    fail "the typed text did not show: $(tail -c 1500 "$TEST_DIR/pty.out")"
mock_stop 4
# The line went to the agent, in the turn that it ran, and not to the session.
assert_request 2 "'also-count-twice' in str(r['body']['input'][-1])"
assert_no_request "r['body']['input'][-1].get('content') == 'also-count-twice' and 'You are a fyai sub-agent' not in str(r['body']['input'])"
pass
