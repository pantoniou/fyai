#!/bin/bash
# SPDX-License-Identifier: MIT
# `/event SOURCE KIND JSON` makes an event of any source by hand: a source of
# the MCP client, or a built-in one (`monitor`, `fleet`, `agents`). The event is checked against its kind and goes
# through the principals and the route of its source, and the text that the
# model reads is the one a real event has. `/mcp event` stays as an alias.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start event_command.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"

server="mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG'}, cwd: '$TEST_DIR', events: true, principals: {U1: owner}}"
drop='monitor/events/route=[{when: {properties: {principal: {const: dropme}}}, do: drop}, {when: {properties: {data: {required: [lines], properties: {lines: {pattern: "^debug:"}}}}}, do: drop}]'

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true --set "$server" \
    --set "$drop" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: '/event monitor lines {"monitor": "hand", "lines": "typed line\n"}'
  - wait: Manual seen.
    timeout: session
  - type: '/event --id ended-1 monitor ended {"monitor": "hand", "state": "limit", "seconds": 7}'
  - wait-screen: "event: ended-1 of monitor"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id drop-1 monitor lines {"monitor": "dropme", "lines": "never read\n"}'
  - wait-screen: "event: drop-1 of monitor"
    timeout: session
  - type: '/event --id drop-2 monitor lines {"monitor": "hand", "lines": "debug: hidden by pattern\n"}'
  - wait-screen: "event: drop-2 of monitor"
    timeout: session
  - type: '/event fleet session_state {"session": "p:b", "branch": "b", "state": "idle", "last": "hand done"}'
  - wait: Manual seen.
    timeout: session
  - type: '/event monitor lines {"lines": 1}'
  - wait-screen: "the event was rejected"
    timeout: session
  - type: '/event nosuch thing {}'
  - wait-screen: "is no event source of this session"
    timeout: session
  - type: '/event agents message {"principal": "user", "from": "peer", "text": "by agents"}'
  - wait-screen: "of agents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id hand-2 src message {"user": "U1", "channel": "C9", "ts": "9.9", "text": "by event"}'
  - wait-screen: "event: hand-2 of src"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/mcp event --id hand-3 src message {"user": "U1", "channel": "C9", "ts": "9.8", "text": "by alias"}'
  - wait-screen: "mcp: event hand-3 of src"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events by hand went wrong"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
# The text of a real event, with no mark of a stranger: a monitor is trusted
# as the owner is.
assert "[monitor 'hand'] typed line" in text, text
assert "[monitor 'hand' ended: its time limit of 7 seconds passed; start it again to go on]" in text, text
assert "[session 'p:b' idle]\nhand done" in text, text
assert "[message 'peer']\nby agents" in text, text
assert "by event" in text and "by alias" in text, text
# The route dropped it, and the event with no monitor was rejected.
assert "never read" not in text, text
assert "hidden by pattern" not in text, text
assert "not the owner" not in text.split("by event")[0], text
PY

mock_stop
pass
