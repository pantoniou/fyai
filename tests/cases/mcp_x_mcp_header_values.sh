#!/bin/bash
# SPDX-License-Identifier: MIT
# x-mcp-header values: a long string goes whole, an integer keeps all its
# digits, an empty value sends an empty header, and a value with
# outer spaces is encoded.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

mock_start mcp_x_mcp_header_values.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set tools=false --set builtin_shell=false \
	--set mcp/enabled=true --set mcp/protocol=auto \
	--set "mcp/endpoint='$MOCK_URL/mcp'" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use the MCP echo tool"
assert_status 0
assert_stdout_contains "MCP call completed."
assert_request 3 '__import__("base64").b64decode(r["mcp_param_text"][9:-2]).decode() == "a" * 510 + "\u00e9" + "b" * 100'
assert_request 3 'r["mcp_param_region"] == "12345678901"'
assert_request 5 'r["mcp_param_text"] == "" and r["mcp_param_region"] == "1234567"'
assert_request 7 'r["mcp_param_text"] == "=?base64?IHBhZCA=?=" and r["mcp_param_region"] == "true"'
mock_stop 9
pass
