#!/bin/bash
# SPDX-License-Identifier: MIT
# The status that the model set is stored with its call: a session that is
# opened again shows it in the header, as it was at the end of the exchange.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" -I - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


status = {"state": "done", "progress": 65,
          "message": "Deployed RESTOREMARK"}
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
pty_run "$TEST_DIR/first.out" \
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
  - wait-screen: "RESTOREMARK"
PTY
    fail "the status did not reach the header: $(tail -c 1500 "$TEST_DIR/first.out")"
mock_stop 2

# Open the session again: no turn runs. The page replays the tool echo, and
# the header holds the message too, so it shows twice.
mock_start ui_reflow.json
pty_run "$TEST_DIR/second.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
cols: 200
timeout: 30
steps:
  - type: "   "
  - wait-count: RESTOREMARK
    count: 2
    timeout: session
PTY
    fail "the status was not restored: $(tail -c 1500 "$TEST_DIR/second.out")"
pass
