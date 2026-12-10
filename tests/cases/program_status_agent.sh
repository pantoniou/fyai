#!/bin/bash
# SPDX-License-Identifier: MIT
# A sub-agent is a child record of the program status: agent/NAME is working
# while it runs and done when it completes. The parent holds the terminal and
# reports it from the state the agent sent over JSON-RPC.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_background.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/program_status=osc \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
timeout: 30
steps:
  - type: start background work
  - wait: Picked up the report.
    timeout: session
PTY
    fail "the session failed: $(tail -c 1500 "$TEST_DIR/pty.out")"

"$PYTHON" -I - "$TEST_DIR/pty.out" <<'PY' || fail "the agent record is wrong"
import re
import sys

data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
reps = []
for body in re.findall(r"\x1b\]7501;(state=[^\x1b\x07]*)(?:\x1b\\|\x07)", data):
    reps.append(dict(p.split("=", 1) for p in body.split(":") if "=" in p))
agent = [r for r in reps if r.get("id") == "agent/bg"]
if not agent:
    sys.exit("no record for the agent: %r" % reps)
if agent[0]["state"] != "working":
    sys.exit("the agent did not start as working: %r" % agent)
if agent[-1]["state"] != "done":
    sys.exit("the agent did not end as done: %r" % agent)
for a, b in zip(agent, agent[1:]):
    if a == b:
        sys.exit("a record was sent twice in a row: %r" % a)
if reps[-1] != {"state": "clear"}:
    sys.exit("leaving did not clear every record: %r" % reps[-1])
PY
pass
