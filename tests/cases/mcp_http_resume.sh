#!/bin/bash
# SPDX-License-Identifier: MIT
# Legacy HTTP: the server cuts the stream of a call after an event id. fyai
# waits the retry time, GETs with Last-Event-ID, and takes the result there.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
log="$TEST_DIR/http.jsonl"
mock_start mcp_http_resume.json
mkfifo "$TEST_DIR/mcp-port"
env MCP_ERA=legacy MCP_HTTP_LOG="$log" MCP_HTTP_PORT="$TEST_DIR/mcp-port" \
	"$PYTHON" "$TESTS_DIR/mock/mock_mcp_http.py" &
server=$!
fyai_test_on_exit "kill $server 2>/dev/null || true"
read -r port <"$TEST_DIR/mcp-port"
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=legacy \
	--set "mcp/servers/srv={endpoint: 'http://127.0.0.1:$port/mcp'}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use srv resume"
assert_status 0
assert_stdout_contains "Resume done."
assert_request 1 '"resume done" in str(r["body"]["messages"][-1])'
mock_stop 2
"$PYTHON" - "$log" <<'PY' || fail "the call was not resumed"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
assert len([r for r in rows if r["method"] == "tools/call"]) == 1, rows
assert {"method": "GET", "last": "cut-1"} in rows, rows
PY
pass
