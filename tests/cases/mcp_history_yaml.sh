#!/bin/bash
# SPDX-License-Identifier: MIT
# `fyai history` draws the JSON result of an MCP tool as the same folded YAML
# that the live draw showed, not as one raw line cut at the edge.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_events.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"
TEXT='alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega'
export MCP_EVENTS_RENDER='{"title":"{user} in {channel}","text":"text","hide":["ts"]}'
export MCP_EVENTS_TEXT="$TEXT"
export MCP_EVENTS_JSON_RESULT=1

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --set display/stream=false \
    --set api=chat-completions --set display/markdown=true --set mcp/enabled=true \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG', MCP_EVENTS_RENDER: '$MCP_EVENTS_RENDER', MCP_EVENTS_TEXT: '$TEXT', MCP_EVENTS_JSON_RESULT: '1'}, cwd: '$TEST_DIR', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY


pty_run "$TEST_DIR/history.out" \
    "$FYAI_BIN" -b main -k test-key --set display/markdown=true history <<'PTY'
timeout: 30
ready: use src echo
steps: []
PTY

"$PYTHON" - "$TEST_DIR/history.out" <<'PY' || fail "history does not draw the MCP result as YAML"
import re, sys
raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()
text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", raw)
assert '{"echo"' not in text, text
assert "echo: hello" in text and "items:" in text, text
PY

pass
