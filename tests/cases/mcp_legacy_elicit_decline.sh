#!/bin/bash
# SPDX-License-Identifier: MIT
# A session that no user watches does not declare elicitation, and declines a
# form that a server asks anyway, without a hang.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-elicit.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ELICIT_PROBE: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_stdout_contains "Stdio MCP completed."
mock_stop 2

"$PYTHON" - "$log" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
init = [r["request"] for r in rows if r.get("request", {}).get("method") == "initialize"][0]
assert "elicitation" not in init["params"]["capabilities"], init
answer = [r["elicit_answer"] for r in rows if "elicit_answer" in r][0]
assert answer["id"] == "srv-elicit" and answer["result"] == {"action": "decline"}, answer
PY
pass
