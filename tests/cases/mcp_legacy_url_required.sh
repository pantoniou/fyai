#!/bin/bash
# SPDX-License-Identifier: MIT
# A legacy server answers tools/call with -32042 (URLElicitationRequired):
# fyai asks for the consent to open the page (--answer 1), and sends the call
# again once, as it was. When the page is declined (--answer 2) the call fails
# with a tool error and is not sent again.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run_case() {
	local name=$1 calls=$2 log
	shift 2
	log="$TEST_DIR/stdio-$name.jsonl"
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true "$@" \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_URL_REQUIRED: 'https://example.invalid/login'}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	mock_stop 2
	"$PYTHON" - "$log" "$calls" <<'PY' || fail "the calls of $name"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
calls = [r["request"] for r in rows if r.get("request", {}).get("method") == "tools/call"]
assert len(calls) == int(sys.argv[2]), len(calls)
if len(calls) == 2:
    assert calls[0]["params"]["arguments"] == calls[1]["params"]["arguments"], calls
    assert calls[0]["id"] != calls[1]["id"], calls
    assert "inputResponses" not in calls[1]["params"], calls
PY
}

run_case accept 2 --answer 1
assert_stdout_contains "Stdio MCP completed."
run_case decline 1 --answer 2
pass
