#!/bin/bash
# SPDX-License-Identifier: MIT
# The program status is part of the header of the page, the {status} of the
# prompt_top template: the state, the bar of the progress and the message of
# what the model set stay after its turn, and the footer holds none of it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" -I - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


status = {"state": "blocked", "kind": "permission", "progress": 65,
          "message": "Approve the deploy"}
first = [delta({"role": "assistant"}), delta({"tool_calls": [{
    "index": 0, "id": "call_0", "type": "function",
    "function": {"name": "program_status",
                 "arguments": json.dumps(status)}}]}),
    delta({}, "tool_calls")]
second = [delta({"role": "assistant"}), delta({"content": "Waiting."}),
          delta({}, "stop")]
json.dump({"steps": [{"done": True, "sse": first},
                     {"done": True, "sse": second}]},
          open(sys.argv[1], "w"))
PY

mock_start "$TEST_DIR/scenario.json"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
cols: 200
timeout: 30
steps:
  - type: go
  - wait: Waiting.
    timeout: session
  - wait-screen: "blocked (permission)"
  - wait-screen: "65%"
  - wait-screen: "Approve the deploy"
PTY
    fail "the status did not reach the header: $(tail -c 1500 "$TEST_DIR/pty.out")"
pass
