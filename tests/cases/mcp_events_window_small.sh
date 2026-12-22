#!/bin/bash
# SPDX-License-Identifier: MIT
# A burst of events past a small window (event_window: 4): fyai stops the stream instead of
# rejecting the overflow, and starts it again from its cursor when the first
# turn has published; all twenty events reach the model, none is rejected.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_events_flood.json
LOG="$TEST_DIR/events-window-small.jsonl"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_LOG: '$LOG', MCP_EVENTS_MODE: flood}, cwd: '$TEST_DIR', events: true, event_window: 4}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: flood-20
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" "$LOG" <<'PY' || fail "the events of the burst"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if isinstance(m.get("content"), str))
for i in range(1, 21):
    assert "id=\"flood-%d\"" % i in text, i
rows = [json.loads(l) for l in open(sys.argv[2])]
streams = [r for r in rows if r["method"] == "events/stream"]
assert len(streams) >= 2, streams
assert streams[-1]["params"]["cursor"], streams
assert not any(r["method"] == "notifications/io.github.pantoniou.fyai/outcome"
               and r["params"]["outcome"] == "rejected" for r in rows)
PY
mock_stop
pass
