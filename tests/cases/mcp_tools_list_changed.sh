#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/list_changed: the client lists the tools again and offers the new ones
# to the model at its next request. A modern server says it on the
# subscriptions/listen request; a legacy one on its output. A tools/call
# carries a progressToken.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

for era in legacy modern; do
	log="$TEST_DIR/stdio-lc-$era.jsonl"
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true --set mcp/protocol=$era \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: $era, MCP_LIST_CHANGED: '1'}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	assert_request 1 'any(t["function"]["name"] == "mcp__local__echo2" for t in r["body"]["tools"])'
	assert_request 1 'all(t["function"]["name"] != "mcp__local__echo" for t in r["body"]["tools"])'
	mock_stop 2
	"$PYTHON" - "$log" "$era" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
reqs = [r["request"] for r in rows if "request" in r]
methods = [r["method"] for r in reqs]
if sys.argv[2] == "modern":
    assert "subscriptions/listen" in methods, methods
    listen = [r for r in reqs if r["method"] == "subscriptions/listen"][0]
    assert listen["params"]["notifications"] == {"toolsListChanged": True}, listen
call = [r for r in reqs if r["method"] == "tools/call"][0]
assert call["params"]["_meta"]["progressToken"] == call["id"], call
assert any("relist" in r for r in rows), "no new tools/list"
PY

	# A change between the pages of a relist is not lost.
	log="$TEST_DIR/stdio-paged-$era.jsonl"
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true --set mcp/protocol=$era \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: $era, MCP_LIST_CHANGED: paged}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	assert_request 1 '[t["function"]["name"] for t in r["body"]["tools"] if t["function"]["name"].startswith("mcp__")] == ["mcp__local__echo2"]'
	mock_stop 2
done

# A listen that the server ends is started again.
log="$TEST_DIR/stdio-listen.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_LIST_CHANGED: '0', MCP_LISTEN_DROP: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_request 1 '"mcp__local__echo2" in [t["function"]["name"] for t in r["body"]["tools"]]'
mock_stop 2
pass
