#!/bin/bash
# SPDX-License-Identifier: MIT
# A task that the server finishes long before the poll is due: fyai adds the
# id of the task to the taskIds of subscriptions/listen, takes the
# notification of the task as the signal to poll at once, and gives the result
# to the model, in much less time than the 20 s poll interval.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/stdio-task-notify.jsonl"
mock_start mcp_stdio.json
start=$SECONDS
run_fyai --set api=chat-completions --set display/stream=false \
	--set mcp/enabled=true --set mcp/protocol=modern \
	--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: modern, MCP_TASK: '1', MCP_TASK_NOTIFY: '1', MCP_LIST_CHANGED: '1'}}" \
	--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
assert_status 0
[ $((SECONDS - start)) -lt 15 ] || fail "the task was polled at the interval, not on the notification"
assert_request 1 'any(m.get("role") == "tool" and "task done" in json.dumps(m["content"]) for m in r["body"]["messages"])'
mock_stop 2

"$PYTHON" - "$log" <<'PY' || fail "the subscription of the task"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
reqs = [r["request"] for r in rows if "request" in r]
listens = [r for r in reqs if r["method"] == "subscriptions/listen"]
assert any(r["params"]["notifications"].get("taskIds") == ["T1"]
           for r in listens), listens
assert [r["method"] for r in reqs].count("tasks/get") == 1, [r["method"] for r in reqs]
PY
pass
