#!/bin/bash
# SPDX-License-Identifier: MIT
# A sub-agent that calls program_status does not write to the footer of the
# root: it tells its parent, which reports the status as the record agent/NAME
# and shows it on the live head of the agent.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_status.json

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

"$PYTHON" -I - "$TEST_DIR/pty.out" <<'PY' || fail "the status of the agent is wrong"
import base64
import re
import sys

data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
reps = []
for body in re.findall(r"\x1b\]7501;(state=[^\x1b\x07]*)(?:\x1b\\|\x07)", data):
    kv = dict(p.split("=", 1) for p in body.split(":") if "=" in p)
    if "msg" in kv:
        kv["msg"] = base64.b64decode(kv["msg"]).decode()
    reps.append(kv)
own = [r for r in reps if r.get("id") == "agent/bg" and
       r.get("msg") == "Compiling the parts"]
if not own or own[0].get("progress") != "40" or own[0]["state"] != "working":
    sys.exit("the agent's own status did not reach the terminal: %r" % reps)
# The root record never carries what the agent said.
if any("id" not in r and r.get("msg") == "Compiling the parts" for r in reps):
    sys.exit("the agent's status reached the root record: %r" % reps)
PY
pass
