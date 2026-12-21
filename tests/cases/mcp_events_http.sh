#!/bin/bash
# SPDX-License-Identifier: MIT
# A modern MCP server over HTTP with the Events extension: its events come on
# the events/stream that fyai keeps open for each type (a POST answered with
# server-sent events). fyai subscribes again when the server closes a stream,
# and rejects an event that fails its schema. A server that refuses the stream
# sends no events.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"

# Start the server and read its port; the read waits for it.
http_server() {
	mkfifo "$TEST_DIR/mcp-port"
	env "$@" MCP_EVENTS_LOG="$EVENTS_LOG" MCP_HTTP_PORT="$TEST_DIR/mcp-port" \
		MCP_CLIENT_TRACE="$TEST_DIR/trace.log" \
		"$PYTHON" "$TESTS_DIR/mock/mock_mcp_events_http.py" &
	server=$!
	fyai_test_on_exit "kill $server 2>/dev/null || true"
	read -r port <"$TEST_DIR/mcp-port"
	rm -f "$TEST_DIR/mcp-port"
}

mock_start mcp_events.json
http_server
export FYAI_TRACE="$TEST_DIR/trace.log"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true \
    --set "mcp/servers/src={endpoint: 'http://127.0.0.1:$port/mcp', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY
grep -q "rejected" "$TEST_DIR/pty.out" || fail "the rejection was not shown"
mock_stop 2

# The model gets the three good events, framed as external data.
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events did not reach the model as expected"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[-1]["body"]["messages"]
                 if isinstance(m.get("content"), str))
assert "[event 'src/message'] C0123/1.1" in text, text
assert "[event 'src/note'] note-2" in text, text
assert "[event 'src/note'] note-3" in text, text
assert "C0123/1.2" not in text, text
PY

"$PYTHON" - "$EVENTS_LOG" <<'PY' || fail "the server did not see what it should"
import json, sys
rows = [json.loads(line) for line in open(sys.argv[1])]
frames = [r["frame"] for r in rows]
methods = [f.get("method") for f in frames]
# The modern era over HTTP: no session, the version and the headers.
assert all(r["session"] is None for r in rows), rows
assert all(r["version"] == "2026-07-28" for r in rows), rows
assert methods[0] == "server/discover", methods
streams = [r for r in rows if r["frame"].get("method") == "events/stream"]
assert all(r["mcp_method"] == "events/stream" for r in streams), streams
assert sorted({r["mcp_name"] for r in streams}) == ["message", "note"], streams
# The stream of `message` opened again after the server closed it.
assert len([r for r in streams if r["mcp_name"] == "message"]) >= 2, streams
assert methods.index("events/list") < methods.index("events/stream"), methods
OUT = "notifications/io.github.pantoniou.fyai/outcome"
assert OUT not in methods, methods       # the server did not ask for it
PY

# A server that refuses the stream: the session says so and goes on.
kill "$server" 2>/dev/null || true
wait "$server" 2>/dev/null || true
http_server MCP_HTTP_NO_STREAM=1
pty_run "$TEST_DIR/pty-refused.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true \
    --set "mcp/servers/src={endpoint: 'http://127.0.0.1:$port/mcp', events: true}" \
    --set "api_url=http://127.0.0.1:1/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - wait-screen: "refused the stream of its events"
    timeout: session
  - type: /exit
PTY
pass
