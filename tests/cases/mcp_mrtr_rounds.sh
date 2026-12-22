#!/bin/bash
# SPDX-License-Identifier: MIT
# A modern server answers tools/call with input_required three times in a
# row: fyai answers each round and sends the call again, with the
# requestState of the round before, and the fourth answer completes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-mrtr-rounds.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern --answer Ada --answer Ada --answer Ada \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_MRTR_ROUNDS: '3'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_stdout_contains "Stdio MCP completed."
mock_stop 2

"$PYTHON" - "$log" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
calls = [r["request"] for r in rows if r.get("request", {}).get("method") == "tools/call"]
assert len(calls) == 4, calls
assert len({c["id"] for c in calls}) == 4, calls
assert "requestState" not in calls[0]["params"], calls[0]
assert [c["params"]["requestState"] for c in calls[1:]] == \
    ["state-1", "state-2", "state-3"], calls
for c in calls[1:]:
    assert c["params"]["inputResponses"]["f"]["content"] == {"name": "Ada"}, c
PY
pass
