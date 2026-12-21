#!/bin/bash
# SPDX-License-Identifier: MIT
# A legacy stdio server asks a form. A terminal with --answer values takes one
# value for each question, and the server gets accept with the content.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-form.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --answer Ada \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ELICIT_PROBE: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_stdout_contains "Stdio MCP completed."
mock_stop 2

"$PYTHON" - "$log" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
init = [r["request"] for r in rows if r.get("request", {}).get("method") == "initialize"][0]
assert "form" in init["params"]["capabilities"]["elicitation"], init
answer = [r["elicit_answer"] for r in rows if "elicit_answer" in r][0]
assert answer["result"] == {"action": "accept", "content": {"name": "Ada"}}, answer
PY
pass
