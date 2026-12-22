#!/bin/bash
# SPDX-License-Identifier: MIT
# An authorization response from another issuer (RFC 9207) is refused.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_oauth_login.json
export PATH="$TESTS_DIR/mock:$PATH"
export FYAI_BROWSER_ISS="https://evil.example"

run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true \
	--set "mcp/servers/default={endpoint: '$MOCK_URL/mcp', auth: \
{type: oauth, allow_browser: true}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" \
	-m mock-model "connect MCP"
assert_stderr_contains "from another issuer"
assert_no_request 'r["path"] == "/oauth/token" and "code=mcp-test-code" in r["body"]'

mock_stop 5
pass
