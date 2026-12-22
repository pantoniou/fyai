#!/bin/bash
# SPDX-License-Identifier: MIT
# The user interrupts a call over HTTP that the server holds open. The end of
# the connection is the cancel in the modern era; a legacy server also gets
# notifications/cancelled with the id of the call, in a POST of its own.
set -eu
. "$(dirname "$0")/../harness.sh"

run() {
	local era=$1 log
	fyai_test_setup
	log="$TEST_DIR/http-$era.jsonl"
	mock_start mcp_http_hang.json
	mkfifo "$TEST_DIR/mcp-port"
	env MCP_ERA="$era" MCP_HTTP_LOG="$log" MCP_HTTP_PORT="$TEST_DIR/mcp-port" \
		"$PYTHON" "$TESTS_DIR/mock/mock_mcp_http.py" &
	server=$!
	fyai_test_on_exit "kill $server 2>/dev/null || true"
	read -r port <"$TEST_DIR/mcp-port"
	pty_run "$TEST_DIR/pty.out" \
	    "$FYAI_BIN" -k test-key --set display/stream=false \
	    --set api=chat-completions --set mcp/enabled=true \
	    --set mcp/protocol="$era" \
	    --set "mcp/servers/srv={endpoint: 'http://127.0.0.1:$port/mcp'}" \
	    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY
timeout: 30
steps:
  - type: use srv hang
  - wait-file: "$log"
    contains: tools/call
    timeout: 20
  - write: "\x03"
  - wait-file: "$log"
    contains: gone
    timeout: 15
  - type: /exit
PTY
	"$PYTHON" - "$log" "$era" <<'PY' || fail "the cancel of $era"
import json, sys, time
path, era = sys.argv[1:3]
# The server records the close and the notification in either order.
for _ in range(100):
    rows = [json.loads(l) for l in open(path)]
    gone = any(r.get("gone") for r in rows)
    told = any(r.get("method") == "notifications/cancelled" for r in rows)
    if gone and (told or era != "legacy"):
        break
    time.sleep(0.05)
call, = [r for r in rows if r.get("method") == "tools/call"]
assert any(r.get("gone") for r in rows), "the connection stayed open"
cancels = [r for r in rows if r.get("method") == "notifications/cancelled"]
if era == "legacy":
    assert [c["requestId"] for c in cancels] == [call["id"]], (cancels, call)
else:
    assert not cancels, cancels
PY
	mock_stop
	kill "$server" 2>/dev/null || true
}

run modern
run legacy
pass
