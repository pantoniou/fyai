#!/bin/bash
# SPDX-License-Identifier: MIT
# The tasks extension: a modern server answers tools/call with a task. The
# client declares the extension, polls tasks/get, answers the input that the
# task needs with tasks/update, and gives the final result to the model.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-task.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_TASK: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_request 1 'any(m.get("role") == "tool" and "task done" in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2

"$PYTHON" - "$log" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
reqs = [r["request"] for r in rows if "request" in r and
        r["request"]["method"] != "subscriptions/listen"]
methods = [r["method"] for r in reqs]
assert methods[-5:] == ["tools/call", "tasks/get", "tasks/get", "tasks/update", "tasks/get"], methods
call = reqs[-5]
ext = call["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"]["extensions"]
assert "io.modelcontextprotocol/tasks" in ext, ext
upd = reqs[-2]["params"]
assert upd["taskId"] == "T1" and upd["inputResponses"]["r"]["roots"], upd
PY

# A server that did not declare the extension gets no tasks/ request.
log="$TEST_DIR/stdio-undeclared.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_TASK: undeclared}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_request 1 'any(m.get("role") == "tool" and "did not ask for" in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2
! grep -q '"tasks/' "$log" || fail "a tasks request without the extension"
pass
