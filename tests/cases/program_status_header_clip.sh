#!/bin/bash
# SPDX-License-Identifier: MIT
# The message of the status in the header takes the room the header has: a
# long message shows whole in a wide terminal, and ends in "…" in a narrow one.
# The tool echo in the page holds the message too: ENDMARK is there once.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" -I - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


status = {"state": "blocked", "kind": "permission", "progress": 65,
          "message": "Approve the deploy of the new build to every region " +
                      "after the checks of the night ran, ENDMARK"}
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
pty_run "$TEST_DIR/wide.out" \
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
  - wait-count: ENDMARK
    count: 2
PTY
    fail "the message was clipped in a wide header: $(tail -c 1500 "$TEST_DIR/wide.out")"

mock_start "$TEST_DIR/scenario.json"
pty_run "$TEST_DIR/narrow.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
cols: 80
timeout: 30
steps:
  - type: go
  - wait: Waiting.
    timeout: session
  - wait-screen: "…"
  - wait-count: ENDMARK
    count: 1
PTY
    fail "the message was not clipped: $(tail -c 1500 "$TEST_DIR/narrow.out")"
pass
