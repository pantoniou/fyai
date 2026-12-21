#!/bin/bash
# SPDX-License-Identifier: MIT
# Events of one source that reach one turn out of order are put in the order
# of their timestamps (doc/mcp-modern-plan.md 9.9), also across time zones.
set -eu
. "$(dirname "$0")/../harness.sh"

# $1: the mode of the mock. $2 and $3: the ids, in the order to expect.
run() {
	local mode=$1 first=$2 second=$3
fyai_test_setup
mock_start mcp_events.json
LOG="$TEST_DIR/events-std.jsonl"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_LOG: '$LOG', MCP_EVENTS_MODE: '$mode'}, cwd: '$TEST_DIR', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" "$first" "$second" <<'PY' || fail "the order of $mode"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[-1]["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
first, second = sys.argv[2], sys.argv[3]
assert first in text and second in text, text
assert text.index(first) < text.index(second), text
PY
mock_stop 2
}

run order note-2 note-1
# A date that does not exist is no time.
run order-date note-1 note-2
pass
