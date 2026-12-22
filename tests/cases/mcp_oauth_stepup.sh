#!/bin/bash
# SPDX-License-Identifier: MIT
# A 403 insufficient_scope on a tool call authorizes again with the scope that
# the challenge names, and the call is repeated with the new token.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_oauth_stepup.json
export PATH="$TESTS_DIR/mock:$PATH"
export FYAI_BROWSER_URL_LOG="$TEST_DIR/browser.log"

run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=legacy \
	--set "mcp/servers/default={endpoint: '$MOCK_URL/mcp', auth: \
{type: oauth, allow_browser: true}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" \
	-m mock-model "call the tool"
assert_status 0
assert_stdout_contains "Stepped up."
assert_any_request \
	'r["path"] == "/mcp" and r["auth"] == "Bearer token-b" and "tools/call" in str(r["body"])'
grep -q "scope=admin" "$TEST_DIR/browser.log" || fail "the scope was not asked for"

mock_stop 15
pass
