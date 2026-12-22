#!/bin/bash
# SPDX-License-Identifier: MIT
# A server that never stops asking for input: mcp/mrtr_rounds=2 lets fyai
# answer two rounds, and the third request fails the call with a tool error
# that the model sees.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-mrtr-limit.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern --set mcp/mrtr_rounds=2 --answer Ada --answer Ada \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_MRTR_ROUNDS: '99'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_stdout_contains "Stdio MCP completed."
mock_stop 2

"$PYTHON" - "$log" "$TEST_DIR/requests.jsonl" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
calls = [r["request"] for r in rows if r.get("request", {}).get("method") == "tools/call"]
assert len(calls) == 3, len(calls)
reqs = [json.loads(l) for l in open(sys.argv[2])]
text = json.dumps(reqs[-1]["body"]["messages"])
assert "asked for input too many times" in text, text[-600:]
PY
pass
