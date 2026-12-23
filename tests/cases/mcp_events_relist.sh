#!/bin/bash
# SPDX-License-Identifier: MIT
# The event types of a server change while it runs: the subscription of a type
# that went is cancelled, and the new types are subscribed to, also after a
# change that came while the types were being listed.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

log="$TEST_DIR/relist.jsonl"
mock_start mcp_events.json
pty_run "$TEST_DIR/pty.out" \
	"$FYAI_BIN" -b main -k test-key --set display/stream=false \
	--set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
	--set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_LOG: '$log', MCP_EVENTS_MODE: relist}, cwd: '$TEST_DIR', events: true}" \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY
mock_stop

"$PYTHON" - "$log" <<'PY' || fail "the subscriptions after the relist"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
streams = {r["params"]["name"]: r["id"]
           for r in rows if r["method"] == "events/stream"}
assert sorted(streams) == ["fourth", "note", "other", "third"], streams
assert len([r for r in rows if r["method"] == "events/stream"]) == 4, rows
cancelled = [r["params"]["requestId"] for r in rows
             if r["method"] == "notifications/cancelled"]
assert streams["note"] in cancelled, (streams, cancelled)
PY
pass
