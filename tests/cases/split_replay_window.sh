#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a split client replays an exchange with more turns than its
# default sync window. The worker must extend the window back to the exchange's
# user message so the client has every tool result referenced by the display
# output, rather than starting mid-exchange and reporting missing tool results.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# One prompt, 40 rounds of read_file, then the answer: about 80 turns.
"$PYTHON" - "$TEST_DIR/long.json" <<'PY'
import json
import sys

steps = []
for i in range(40):
    steps.append({"response": {
        "id": "chatcmpl-r%d" % i, "object": "chat.completion",
        "created": 1735689600, "model": "mock-model",
        "choices": [{"index": 0, "finish_reason": "tool_calls", "message": {
            "role": "assistant", "content": None,
            "tool_calls": [{"id": "call_%d" % i, "type": "function",
                            "function": {"name": "read_file",
                                         "arguments": "{\"path\":\"a.txt\"}"}}]}}]}})
steps.append({"response": {
    "id": "chatcmpl-end", "object": "chat.completion",
    "created": 1735689600, "model": "mock-model",
    "choices": [{"index": 0, "finish_reason": "stop", "message": {
        "role": "assistant", "content": "Read it forty times."}}]}})
json.dump({"steps": steps}, open(sys.argv[1], "w"))
PY
echo "line of a" >a.txt
mock_start "$TEST_DIR/long.json"
run_fyai --set display/markdown=true --set api=chat-completions \
	 --set display/stream=false \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "read a"
assert_status 0
mock_stop 41

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --set display/markdown=true \
	--set display/screen=fullscreen --cast "$TEST_DIR/session.cast" \
	-b main -m mock-model -i <<'PTY'
cols: 100
rows: 30
steps:
  - wait-screen: "Read it forty times."
    timeout: session
  - type: /quit
PTY
"$FYAI_BIN" cast markers "$TEST_DIR/session.cast" >"$TEST_DIR/markers" 2>&1
grep -q "sync: client: answer" "$TEST_DIR/markers" ||
	fail "the recording has no markers: $(cat "$TEST_DIR/markers")"
! grep -q "missing a stored tool result" "$TEST_DIR/markers" ||
	fail "the replay missed a tool result of the exchange"
! grep -q "transcript view is incomplete" "$TEST_DIR/markers" ||
	fail "the transcript view is incomplete"
pass
