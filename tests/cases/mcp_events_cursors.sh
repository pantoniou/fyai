#!/bin/bash
# SPDX-License-Identifier: MIT
# Each event type of a server has a cursor of its own: the next run subscribes
# to each with the cursor of its last published event.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run() {
    local log=$1 mode=${2:-twokinds}
    # Each run waits for a reply of its own: the screen shows the history.
    local seen="Seen ${log##*/}."
    sed "s/Events seen\./$seen/" "$SCENARIOS_DIR/mcp_events.json" >"$log.scenario"
    mock_start "$log.scenario"
    pty_run "$TEST_DIR/pty.out" \
        "$FYAI_BIN" -b main -k test-key --set display/stream=false \
        --set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
        --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_LOG: '$log', MCP_EVENTS_MODE: $mode}, cwd: '$TEST_DIR', events: true}" \
        --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY
timeout: 30
steps:
  - type: use src echo
  - wait: $seen
    timeout: session
  - type: /exit
PTY
    mock_stop
}

# The number of types changes from run to run: one, two, and one again. The
# cursor of a type stays its own.
run "$TEST_DIR/run1.jsonl" push
run "$TEST_DIR/run2.jsonl"
run "$TEST_DIR/run3.jsonl" push
run "$TEST_DIR/run4.jsonl"

"$PYTHON" - "$TEST_DIR"/run{1,2,3,4}.jsonl <<'PY' || fail "the cursors of the subscriptions"
import json, sys
def streams(path):
    rows = [json.loads(l) for l in open(path)]
    return {r["params"]["name"]: r["params"]["cursor"]
            for r in rows if r["method"] == "events/stream"}
one, two, three, four = map(streams, sys.argv[1:])
assert one == {"note": None}, one
assert two == {"note": "c1", "other": None}, two
assert three == {"note": "c1"}, three
assert four == {"note": "c1", "other": "o1"}, four
PY
pass
