#!/bin/bash
# SPDX-License-Identifier: MIT
# Rich tool results: text, an image (noted, not shown), a resource link, an
# embedded resource, and a user-only item that the model does not get. A
# structuredContent that fits the outputSchema passes; one that breaks it
# fails the call with the problems.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run_rich() {
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/rich.jsonl', MCP_RICH: '$1', MCP_LIST_CHANGED: '$2'}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
}

run_rich good ''
assert_request 1 'any(m.get("role") == "tool" and all(x in json.dumps(m["content"], ensure_ascii=False).replace("\\\"", "\"") for x in ["plain", "[image image/png, 6 bytes, not shown]", "[resource link: test://r", "<resource uri=\"test://t\">inline body</resource>"]) and "for the user" not in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2

run_rich bad ''
assert_request 1 'any(m.get("role") == "tool" and "breaks the output schema" in json.dumps(m["content"]) and "count" in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2

# The output schema holds while the tools are being listed again.
run_rich bad late
assert_request 1 'any(m.get("role") == "tool" and "breaks the output schema" in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2
pass
