#!/bin/bash
# SPDX-License-Identifier: MIT
# x-mcp-header: a modern server marks tool parameters, and the client sends
# them as Mcp-Param-NAME headers (non-ASCII values as =?base64?...?=). A tool
# with a duplicate header name (case-insensitive) is not offered, and nor is a
# tool that marks a number.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

mock_start mcp_x_mcp_header.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set tools=false --set builtin_shell=false \
	--set mcp/enabled=true --set mcp/protocol=auto \
	--set "mcp/endpoint='$MOCK_URL/mcp'" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use the MCP echo tool"
assert_status 0
assert_stdout_contains "MCP call completed."
assert_request 2 '[t["function"]["name"] for t in r["body"]["tools"] if t["function"]["name"].startswith("mcp__")] == ["mcp__default__echo"]'
assert_request 3 'r["body"]["method"] == "tools/call" and r["mcp_param_text"] == "hello" and r["mcp_param_region"] == "=?base64?Y2Fmw6k=?="'
mock_stop 5
pass
