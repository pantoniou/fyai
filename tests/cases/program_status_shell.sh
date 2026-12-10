#!/bin/bash
# SPDX-License-Identifier: MIT
# A shell session of the model is a child record of the program status:
# shell/NAME is working while the program runs, and done when the model closes
# it. Leaving clears every record. The root record is not touched by it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start shell_session.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/program_status=osc \
    --set tools=true --set api=chat-completions \
    --set shell/input_poll_ms=0 \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
timeout: 30
rows: 60
steps:
  - type: drive the shell
  - wait-screen: done.
    timeout: session
PTY
    fail "the session failed: $(tail -c 1500 "$TEST_DIR/pty.out")"

"$PYTHON" -I - "$TEST_DIR/pty.out" <<'PY' || fail "the shell record is wrong"
import re
import sys

data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
reps = []
for body in re.findall(r"\x1b\]7501;(state=[^\x1b\x07]*)(?:\x1b\\|\x07)", data):
    kv = dict(p.split("=", 1) for p in body.split(":") if "=" in p)
    reps.append(kv)
box = [r for r in reps if r.get("id") == "shell/box"]
if not box:
    sys.exit("no record for the shell: %r" % reps)
if box[0]["state"] != "working":
    sys.exit("the shell did not start as working: %r" % box)
# Closed on purpose: it ends as done, not as an error.
if box[-1]["state"] != "done":
    sys.exit("the closed shell did not end as done: %r" % box)
if any(r["state"] == "clear" and "id" not in r for r in reps[:-1]):
    sys.exit("the root record was cleared early")
if reps[-1] != {"state": "clear"}:
    sys.exit("leaving did not clear every record: %r" % reps[-1])
for a, b in zip(box, box[1:]):
    if a == b:
        sys.exit("a record was sent twice in a row: %r" % a)
PY

pass
