#!/bin/bash
# SPDX-License-Identifier: MIT
# A modern server answers tools/call with input_required: fyai answers the
# roots and the form (--answer), and sends the call again with a new id,
# inputResponses and the requestState that it got.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-mrtr.jsonl"
mock_start mcp_stdio.json
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern --answer Ada \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_MRTR: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
assert_stdout_contains "Stdio MCP completed."
mock_stop 2

"$PYTHON" - "$log" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
calls = [r["request"] for r in rows if r.get("request", {}).get("method") == "tools/call"]
assert len(calls) == 2, calls
assert calls[0]["id"] != calls[1]["id"], calls
p = calls[1]["params"]
assert p["requestState"] == "state-1", p
assert p["inputResponses"]["f"] == {"action": "accept", "content": {"name": "Ada"}}, p
assert p["inputResponses"]["r"]["roots"][0]["uri"].startswith("file://"), p
assert p["arguments"] == calls[0]["params"]["arguments"], p
PY
pass
