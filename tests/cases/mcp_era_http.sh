#!/bin/bash
# SPDX-License-Identifier: MIT
# The protocol era of an MCP server over HTTP (protocol: auto). A modern
# server answers server/discover, gets Mcp-Method and Mcp-Name headers and
# the version in _meta, and no session. A legacy server answers the probe
# with HTTP 400 or a JSON-RPC error, and is then initialized.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run_http() {
	mock_start "$1.json"
	run_fyai --set api=chat-completions --set display/stream=false \
		--set tools=false --set builtin_shell=false \
		--set mcp/enabled=true --set mcp/protocol=auto \
		--set "mcp/endpoint='$MOCK_URL/mcp'" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use the MCP echo tool"
	assert_status 0
	assert_stdout_contains "MCP call completed."
}

run_http mcp_era_http_modern
assert_request 0 'r["body"]["method"] == "server/discover" and r["mcp_method"] == "server/discover"'
assert_request 0 'r["mcp_protocol_version"] == "2026-07-28"'
assert_request 1 'r["body"]["method"] == "tools/list" and r["mcp_method"] == "tools/list"'
assert_request 1 'r["body"]["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] == "2026-07-28"'
assert_request 3 'r["body"]["method"] == "tools/call" and r["mcp_method"] == "tools/call" and r["mcp_name"] == "echo"'
assert_request 3 'r["body"]["params"]["_meta"]["io.modelcontextprotocol/protocolVersion"] == "2026-07-28" and r["mcp_session_id"] == ""'
mock_stop 5

for s in mcp_era_http_legacy_400 mcp_era_http_legacy_rpc; do
	run_http $s
	assert_request 0 'r["body"]["method"] == "server/discover"'
	assert_request 1 'r["body"]["method"] == "initialize" and r["mcp_protocol_version"] == ""'
	assert_request 3 'r["body"]["method"] == "tools/list" and "_meta" not in r["body"]["params"]'
	assert_request 5 'r["body"]["method"] == "tools/call" and "io.modelcontextprotocol/protocolVersion" not in r["body"]["params"].get("_meta", {}) and r["mcp_method"] == ""'
	mock_stop 7
done
# -32022 on the probe: probe again once with a shared version, no fallback.
run_http mcp_era_http_reprobe
assert_request 0 'r["body"]["method"] == "server/discover"'
assert_request 1 'r["body"]["method"] == "server/discover" and r["mcp_protocol_version"] == "2026-07-28"'
assert_request 2 'r["body"]["method"] == "tools/list" and r["mcp_session_id"] == ""'
mock_stop 6
pass
