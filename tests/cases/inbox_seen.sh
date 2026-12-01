#!/bin/bash
# SPDX-License-Identifier: MIT
# A source that sends again may send an event that a stored turn holds
# already, after a restart. The turns keep the ids of such events, and the
# session reads them back when it starts, so the resend is dropped and the
# model reads the event once.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start inbox_seen.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"
cat >"$TEST_DIR/one.jsonl" <<'JSON'
{"kind": "message", "id": "C1/1.1", "cursor": "c1", "data": {"user": "U0OWNER", "channel": "C1", "ts": "1.1", "text": "resend me text"}}
JSON
cat >"$TEST_DIR/two.jsonl" <<'JSON'
{"kind": "message", "id": "C1/1.1", "cursor": "c1", "data": {"user": "U0OWNER", "channel": "C1", "ts": "1.1", "text": "resend me text"}}
{"kind": "message", "id": "C1/1.2", "cursor": "c2", "data": {"user": "U0OWNER", "channel": "C1", "ts": "1.2", "text": "second event text"}}
JSON

run_session() {
	local list=$1 want=$2
	pty_run "$TEST_DIR/pty.out" \
	    "$FYAI_BIN" -b main -k test-key --set display/stream=false \
	    --set api=chat-completions --set mcp/enabled=true \
	    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG', MCP_EVENTS_ON_LIST: '$list'}, cwd: '$TEST_DIR', events: true, principals: {U0OWNER: owner}}" \
	    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY
timeout: 30
steps:
  - wait: $want
    timeout: session
  - type: /exit
PTY
}

# The first session takes the event.
run_session "$TEST_DIR/one.jsonl" "E1 answered."
# The second starts with a source that sends it again, and a new one.
run_session "$TEST_DIR/two.jsonl" "E2 answered."

"$FYAI_BIN" -b main dump anchors >"$TEST_DIR/dump.yaml" 2>&1
grep -q "seen:" "$TEST_DIR/dump.yaml" ||
	fail "no turn keeps the id of the event: $(head -c 500 "$TEST_DIR/dump.yaml")"
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the resend reached the model"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
# One request for the first event, one for the second: the resend made none.
assert len(reqs) == 2, len(reqs)
text = "\n".join(m["content"] for m in reqs[-1]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert text.count("resend me text") == 1, text
assert text.count("second event text") == 1, text
PY
mock_stop
pass
