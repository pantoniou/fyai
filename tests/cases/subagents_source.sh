#!/bin/bash
# SPDX-License-Identifier: MIT
# What became of a sub-agent is an event of the built-in source `subagents`:
# with no setting the model reads the text it always has, a route of
# `subagents.events` drops an agent's events, and `principals` marks an
# agent as a stranger. `/event` makes the events by hand.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start subagents_source.json

drop='subagents/events/route=[{when: {properties: {principal: {const: noisy}}}, do: drop}]'
trust='subagents/events/principals={stranger: anyone}'

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set "$drop" --set "$trust" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: '/event --id s1 subagents lifecycle {"agent": "w1", "state": "finished", "report": "all done"}'
  - wait-screen: "event: s1 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s2 subagents lifecycle {"agent": "w2", "state": "failed"}'
  - wait-screen: "event: s2 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s3 subagents lifecycle {"agent": "w3", "state": "failed", "report": "it broke"}'
  - wait-screen: "event: s3 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s4 subagents lifecycle {"agent": "w4", "state": "restarted"}'
  - wait-screen: "event: s4 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s5 subagents notice {"agent": "w5", "state": "queued"}'
  - wait-screen: "event: s5 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s6 subagents notice {"agent": "w6", "state": "not_queued"}'
  - wait-screen: "event: s6 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s7 subagents notice {"agent": "w7", "state": "waiting", "ask": "q1"}'
  - wait-screen: "event: s7 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id s8 subagents notice {"agent": "w8", "state": "ask_not_queued", "reason": "no such agent"}'
  - wait-screen: "event: s8 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event --id drop-1 subagents lifecycle {"agent": "noisy", "state": "finished", "report": "never read"}'
  - wait-screen: "event: drop-1 of subagents"
    timeout: session
  - type: '/event --id s9 subagents lifecycle {"agent": "stranger", "state": "finished", "report": "from a stranger"}'
  - wait-screen: "event: s9 of subagents"
    timeout: session
  - wait: Manual seen.
    timeout: session
  - type: '/event subagents lifecycle {"agent": "w9", "state": "bogus"}'
  - wait-screen: "the event was rejected"
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events of the sub-agents went wrong"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
# The text that the model has always read, with no mark of a stranger.
for want in ("[agent 'w1' finished]\nall done",
             "[agent 'w2' failed: no reason was recorded]",
             "[agent 'w3' failed: it broke]",
             "[agent 'w4' restarted: the session was lost and it goes on from "
             "its last stored step; a message sent to it or by it before can "
             "be lost]",
             "[agent_message 'w5' queued]",
             "[agent_message 'w6' not queued]",
             "[agent 'w7' is waiting for input: ask_parent 'q1']",
             "[ask_parent 'w8' not queued]\nno such agent"):
    assert want in text, (want, text)
assert "not the owner" not in text.split("from a stranger")[0], text
# A route dropped the event of `noisy`.
assert "never read" not in text, text
# `principals` marks the stranger: its report is data.
tail = text.split("[agent 'stranger' finished]")[1]
assert "from a stranger" in tail and "not the owner (trust: anyone)" in tail, text
# The bad state was rejected, so the model read nothing of it.
assert "w9" not in text, text
PY

mock_stop
pass
