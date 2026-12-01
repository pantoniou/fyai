#!/bin/bash
# SPDX-License-Identifier: MIT
# `/mcp event` makes an event of a source as if it had sent it: it is checked
# against its kind and routed as any event. With no project server to take
# its conversation, it wakes the session. The source hears neither its
# acknowledgement nor its rejection, and an event that its kind refuses fails
# the command.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_event_manual.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"

server="mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG'}, cwd: '$TEST_DIR', events: true, principals: {U1: owner}, route: [{do: {wake: branch-per-conversation, from: template}}]}"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true --set "$server" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: '/mcp event src message {"user": "U1", "channel": "C9", "text": "no ts"}'
  - wait: rejected
  - type: '/mcp event --id hand-1 src message {"user": "U1", "channel": "C9", "ts": "9.9", "text": "by hand"}'
  - wait: Manual seen.
    timeout: session
  - type: /exit
PTY

grep -q "event hand-1 of src" "$TEST_DIR/pty.out" ||
	fail "the command did not report the event: $(cat "$TEST_DIR/pty.out")"

"$PYTHON" - "$TEST_DIR/requests.jsonl" "$EVENTS_LOG" <<'PY' || fail "the made event went wrong"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert "by hand" in text, text
assert "no ts" not in text, text
rows = [json.loads(l) for l in open(sys.argv[2])]
told = [r for r in rows if r.get("method", "").startswith("notifications/fyai/")
        and r["method"] != "notifications/fyai/ack" or
        (r.get("method") == "notifications/fyai/ack" and "id" in r.get("params", {}))]
assert not told, told
PY

mock_stop 1
pass
