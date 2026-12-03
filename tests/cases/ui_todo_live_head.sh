#!/bin/bash
# SPDX-License-Identifier: MIT
# A call that no band shows, todo_write, gets its title row on the screen of
# the client while the turn still runs, not only when the turn ends. The next
# answer waits for a file that the script makes after the check.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
echo "some notes" > notes.txt

"$PYTHON" - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


todos = {"todos": [
    {"content": "Read the notes", "status": "in_progress", "priority": "high"},
    {"content": "Write the answer", "status": "pending", "priority": "high"}]}
calls = [("todo_write", todos), ("read_file", {"path": "notes.txt"})]
first = [delta({"role": "assistant"}), delta({"content": "Two steps."})]
for i, (name, args) in enumerate(calls):
    first.append(delta({"tool_calls": [{
        "index": i, "id": "call_%d" % i, "type": "function",
        "function": {"name": name, "arguments": json.dumps(args)}}]}))
first.append(delta({}, "tool_calls"))
second = [delta({"role": "assistant"}), delta({"content": "Done."}),
          delta({}, "stop")]
json.dump({"steps": [
    {"done": True, "sse": first},
    {"done": True, "sse": second, "wait_for": "release"}]},
    open(sys.argv[1], "w"))
PY

mock_start "$TEST_DIR/scenario.json"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/markdown=true --set tools=true \
    --set api=chat-completions --set "api_url=$MOCK_URL/v1/chat/completions" \
    -m mock-model -i <<PTY ||
timeout: 30
wait_timeout: 15
steps:
  - type: go on
  - wait-screen: "Write the answer"
    timeout: session
  - wait-screen: "todo Read the notes"
  - touch: "$TEST_DIR/release"
  - wait-screen: Done.
  - wait-screen: "\u276f"
PTY
    fail "no title row for the todo call: $(tail -c 2000 "$TEST_DIR/pty.out")"
mock_stop 2

pass
