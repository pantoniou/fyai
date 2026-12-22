#!/bin/bash
# SPDX-License-Identifier: MIT
# An authorization server without PKCE S256 is refused: no registration.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_oauth_no_s256.json

run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=legacy \
	--set "mcp/servers/default={endpoint: '$MOCK_URL/mcp', auth: {type: oauth}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" \
	-m mock-model "try MCP"
assert_stderr_contains "does not support PKCE S256"
mock_stop 4
pass
