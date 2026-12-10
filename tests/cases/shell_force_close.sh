#!/bin/bash
# SPDX-License-Identifier: MIT
# A forced close kills the whole group of a session, the tool child that
# reports the end of the program among them. The session must still end: it
# is not left stopping, and the list shows no live session afterwards.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" -I - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def call(i, name, args):
    return {"done": True, "sse": [
        {"choices": [{"index": 0, "delta": {"role": "assistant"},
                      "finish_reason": None}]},
        {"choices": [{"index": 0, "delta": {"tool_calls": [{
            "index": 0, "id": "c%d" % i, "type": "function",
            "function": {"name": name, "arguments": json.dumps(args)}}]},
            "finish_reason": None}]},
        {"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]}]}


final = {"done": True, "sse": [
    {"choices": [{"index": 0, "delta": {"role": "assistant"},
                  "finish_reason": None}]},
    {"choices": [{"index": 0, "delta": {"content": "Closed it."},
                  "finish_reason": None}]},
    {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}]}
json.dump({"steps": [
    call(0, "exec_command", {"name": "box", "command": "sh -i",
                             "description": "a shell", "tty": True}),
    call(1, "shell_close", {"name": "box", "force": True}),
    call(2, "list", {"kind": "shells"}),
    final]}, open(sys.argv[1], "w"))
PY

mock_start "$TEST_DIR/scenario.json"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true \
    --set tools=true --set api=chat-completions \
    --set shell/input_poll_ms=0 \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
timeout: 30
steps:
  - type: close the shell hard
  - wait: Closed it.
    timeout: session
PTY
    fail "the session failed: $(tail -c 1500 "$TEST_DIR/pty.out")"

"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the forced close left the session"
import json
import sys

reqs = [json.loads(l) for l in open(sys.argv[1]).read().splitlines()]
msgs = reqs[-1]["body"]["messages"]
tools = [m["content"] for m in msgs if m.get("role") == "tool"]
if not tools:
    sys.exit("no tool results")
last = tools[-1]
if "stopping" in last or '"box"' in last and "live" in last:
    sys.exit("the session is still there: %r" % last)
PY
pass
