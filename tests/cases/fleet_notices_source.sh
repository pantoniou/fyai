#!/bin/bash
# SPDX-License-Identifier: MIT
# What the fleet does about a member (it starts one from the queue, starts it
# again after a crash) and a monitor that runs again are events of the
# built-in sources `fleet` (kind `session_notice`) and `monitor` (kind
# `restarted`): the model reads the text it always had, a route drops them,
# and `/event` makes them by hand.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_notices_source.json

drop='fleet/events/route=[{when: {properties: {principal: {const: "p:quiet"}}}, do: drop}, {when: {properties: {data: {properties: {state: {const: dropped}}}}}, do: drop}]'
mdrop='monitor/events/route=[{when: {properties: {principal: {const: quiet}}}, do: drop}]'

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set "$drop" --set "$mdrop" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: '/event --id n1 fleet session_notice {"session": "p:a", "branch": "a", "state": "started", "reason": "root_lost"}'
  - wait-screen: "event: n1 of fleet"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id n2 fleet session_notice {"session": "p:b", "branch": "b", "state": "restarted", "reason": "process_lost"}'
  - wait-screen: "event: n2 of fleet"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id n3 fleet session_notice {"session": "p:c", "branch": "c", "state": "restarted", "reason": "crashed"}'
  - wait-screen: "event: n3 of fleet"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id n4 fleet session_notice {"session": "p:d", "branch": "d", "state": "started", "reason": "queue_free"}'
  - wait-screen: "event: n4 of fleet"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id n5 fleet session_notice {"session": "p:e", "branch": "e", "state": "dropped", "reason": "queue_failed"}'
  - wait-screen: "event: n5 of fleet"
    timeout: session
  - type: '/event --id n6 fleet session_notice {"session": "p:quiet", "branch": "quiet", "state": "restarted", "reason": "crashed"}'
  - wait-screen: "event: n6 of fleet"
    timeout: session
  - type: '/event --id n7 fleet session_notice {"session": "p:f", "branch": "f", "state": "bogus", "reason": "crashed"}'
  - wait-screen: "the event was rejected"
    timeout: session
  - type: '/event --id m1 monitor restarted {"monitor": "tail", "what": "monitor"}'
  - wait-screen: "event: m1 of monitor"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id m2 monitor restarted {"monitor": "job", "what": "shell"}'
  - wait-screen: "event: m2 of monitor"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id m3 monitor restarted {"monitor": "quiet", "what": "monitor"}'
  - wait-screen: "event: m3 of monitor"
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the notices went wrong"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("[session 'p:a' started: the root was lost before its task started it]",
             "[session 'p:b' restarted: its process was lost; it goes on from its last stored step]",
             "[session 'p:c' restarted: its process crashed; it goes on from its last stored step]",
             "[session 'p:d' started: a place became free for its queued task]",
             "[monitor 'tail' restarted: the session was lost and the command ran again; its earlier output can print again]",
             "[shell 'job' restarted: the session was lost and the command ran again; its earlier output can print again]"):
    assert want in text, (want, text)
# Dropped by a route, by principal and by state; a bad state was rejected.
assert "p:e" not in text and "queued task could not start" not in text, text
assert "p:quiet" not in text and "'quiet'" not in text, text
assert "p:f" not in text, text
assert "not the owner" not in text, text
PY

mock_stop
pass
