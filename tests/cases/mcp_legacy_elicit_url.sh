#!/bin/bash
# SPDX-License-Identifier: MIT
# URL elicitation: the consent is the --answer value (no page is opened in
# batch mode); 1 accepts and 2 declines. An address that is not https is
# declined without asking. The client declares the url mode.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# run NAME URL ANSWER...: one session; the answer of the client to the server
# is in $TEST_DIR/stdio-NAME.jsonl.
run_url() {
	local name="$1" url="$2" log

	shift 2
	log="$TEST_DIR/stdio-$name.jsonl"
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true "$@" \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ELICIT_URL: '$url'}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	mock_stop 2
}

check() {
	"$PYTHON" - "$TEST_DIR/stdio-$1.jsonl" "$2" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
init = [r["request"] for r in rows if r.get("request", {}).get("method") == "initialize"][0]
assert "url" in init["params"]["capabilities"]["elicitation"], init
answer = [r["elicit_answer"] for r in rows if "elicit_answer" in r][0]
assert answer["result"] == {"action": sys.argv[2]}, answer
PY
}

run_url accept https://example.invalid/login --answer 1
check accept accept
run_url decline https://example.invalid/login --answer 2
check decline decline
run_url insecure http://example.invalid/login --answer 1
check insecure decline
run_url loopback http://localhost:8123/login --answer 1
check loopback accept
# A name that only starts like this host, and user information before a
# host, are another host.
run_url suffix http://localhost.example.invalid/login --answer 1
check suffix decline
run_url userinfo http://127.0.0.1@example.invalid/login --answer 1
check userinfo decline
pass
