#!/bin/bash
# SPDX-License-Identifier: MIT
# A call over HTTP that the server answers with a stream: a progress
# notification and then the result. fyai puts a progressToken in the call,
# takes the notification without trouble, and the model gets the result.
# Both eras.
set -eu
. "$(dirname "$0")/../harness.sh"

run() {
	local era=$1 log
	fyai_test_setup
	log="$TEST_DIR/http-$era.jsonl"
	mock_start mcp_http_progress.json
	mkfifo "$TEST_DIR/mcp-port"
	env MCP_ERA="$era" MCP_HTTP_LOG="$log" MCP_HTTP_PORT="$TEST_DIR/mcp-port" \
		"$PYTHON" "$TESTS_DIR/mock/mock_mcp_http.py" &
	server=$!
	fyai_test_on_exit "kill $server 2>/dev/null || true"
	read -r port <"$TEST_DIR/mcp-port"
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true --set mcp/protocol="$era" \
		--set "mcp/servers/srv={endpoint: 'http://127.0.0.1:$port/mcp'}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use srv progress"
	assert_status 0
	assert_stdout_contains "Progress done."
	mock_stop 2
	"$PYTHON" - "$log" "$era" <<'PY' || fail "the call of $era"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
call, = [r for r in rows if r["method"] == "tools/call"]
assert call["token"] is not None, call
if sys.argv[2] == "legacy":
    assert call["session"] == "S1", call
PY
	kill "$server" 2>/dev/null || true
}

run modern
run legacy
pass
