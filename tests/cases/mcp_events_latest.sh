#!/bin/bash
# SPDX-License-Identifier: MIT
# A kind that keeps only the latest event: of a burst of twenty that wait
# while a tool call runs, only the newest reaches the model and the other
# nineteen are dropped as superseded. The server can hint it in the kind
# (_meta), the user can set it with event_policy, and the user wins.
set -eu
. "$(dirname "$0")/../harness.sh"

# run NAME HINT POLICY: HINT is 1 for the hint of the server, POLICY the
# event_policy of the user. With BAD=1 an invalid event ends the burst.
run() {
    local name=$1 hint=$2 policy=$3
    fyai_test_setup
    mock_start mcp_events_latest.json
    LOG="$TEST_DIR/events-$name.jsonl"
    pty_run "$TEST_DIR/pty.out" \
        "$FYAI_BIN" -b main -k test-key --set display/stream=false \
        --set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
        --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_DELIVERY: '1', MCP_EVENTS_HINT: '$hint', MCP_EVENTS_LOG: '$LOG', MCP_EVENTS_MODE: flood, MCP_EVENTS_BAD: '${BAD:-}'}, cwd: '$TEST_DIR', events: true, event_policy: $policy}" \
        --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Listed.
    timeout: session
  - type: /exit
PTY
    "$PYTHON" - "$TEST_DIR/requests.jsonl" "$LOG" "$name" "${BAD:-}" <<'PY' || fail "events of $name"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if isinstance(m.get("content"), str))
rows = [json.loads(l) for l in open(sys.argv[2])]
out = [r["params"] for r in rows
       if r["method"] == "notifications/io.github.pantoniou.fyai/outcome"]
seen = [i for i in range(1, 21) if 'id="flood-%d"' % i in text]
dropped = [o for o in out if o["outcome"] == "dropped"
           and o.get("reason") == "superseded"]
if sys.argv[3] == "queue":
    # The run ends at the first listing: what came is in order, from 1.
    assert seen == list(range(1, len(seen) + 1)) and seen, seen
    assert not dropped, dropped
else:
    assert seen == [20], seen
    assert len(dropped) == 19, out
rejected = [o["eventId"] for o in out if o["outcome"] == "rejected"]
assert rejected == (["flood-bad"] if sys.argv[4] else []), out
row, = json.loads([m["content"] for r in reqs for m in r["body"]["messages"]
                   if m.get("tool_call_id") == "call_list"][0])["sources"]
if sys.argv[3] == "queue":
    assert row["superseded"] == 0 and row["paused"] >= 1, row
else:
    assert row["superseded"] == 19 and row["paused"] == 0, row
    assert row["dropped"] == 0, row
PY
    mock_stop
}

run hint 1 '{}'
run config 0 '{note: {overflow: latest}}'
run queue 1 '{note: {overflow: queue}}'
BAD=1 run rejected 1 '{}'
pass
