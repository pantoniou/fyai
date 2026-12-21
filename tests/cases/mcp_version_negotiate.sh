#!/bin/bash
# SPDX-License-Identifier: MIT
# MCP version negotiation: initialize carries no MCP-Protocol-Version header,
# and a server that answers with a version fyai does not speak is refused
# before it is asked for its tools.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_version_unsupported.json

run_fyai --set api=chat-completions --set display/stream=false \
	--set tools=false --set builtin_shell=false \
	--set mcp/enabled=true --set mcp/protocol=legacy --set "mcp/endpoint='$MOCK_URL/mcp'" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "hello"
assert_status 0
assert_stdout_contains "No MCP tools."

assert_request 0 'r["path"] == "/mcp" and r["body"]["method"] == "initialize"'
assert_request 0 'r["mcp_protocol_version"] == ""'
assert_request 0 'r["body"]["params"]["protocolVersion"] == "2025-11-25"'
assert_request 1 'r["path"] != "/mcp"'
grep -q "unsupported protocol version '2099-01-01'" "$TEST_DIR/stderr" ||
	fail "the unsupported version was not reported"
mock_stop
pass
