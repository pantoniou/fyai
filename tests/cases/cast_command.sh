#!/bin/bash
# SPDX-License-Identifier: MIT
# /cast start records the screen of the session to the next free name of
# display/record_file, the header shows "rec" while it does, and /cast stop
# ends it. The key bound to fyai.cast.toggle does the same. Each recording is
# an asciicast of what the terminal showed, for the owner alone.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_basic.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set "display/record_file=$TEST_DIR/rec-XXX.cast" \
    --set 'display/keys={prompt: {Ctrl-G: fyai.cast.toggle}}' \
    --set display/markdown=true --set display/stream=false \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
cols: 120
timeout: 30
steps:
  - type: "/cast status"
  - wait-screen: not recording
  - type: "/cast start"
  - wait-screen: "● rec"
  - type: first question
  - wait-screen: Hello from the mock provider.
  - type: "/cast stop"
  - wait-screen: recording saved to
  - wait-gone: "● rec"
  - write: "\a"
  - wait-screen: "● rec"
  - write: "\a"
  - wait-gone: "● rec"
PTY
    fail "the recording did not start and stop: $(tail -c 1500 "$TEST_DIR/pty.out")"

[ -f "$TEST_DIR/rec-001.cast" ] || fail "no first recording"
[ -f "$TEST_DIR/rec-002.cast" ] || fail "the key did not make the second recording"
[ ! -e "$TEST_DIR/rec-003.cast" ] || fail "a third recording"
"$PYTHON" -I - "$TEST_DIR/rec-001.cast" "$TEST_DIR/rec-002.cast" <<'PY' || fail "the recordings are not of the session"
import json
import os
import sys

for path in sys.argv[1:]:
    lines = [json.loads(line) for line in open(path)]
    head, events = lines[0], lines[1:]
    assert head["version"] == 2 and head["width"] == 120, head
    assert oct(os.stat(path).st_mode & 0o777) == "0o600", path
    assert [e[0] for e in events] == sorted(e[0] for e in events)
first = "".join(e[2] for e in
                (json.loads(line) for line in open(sys.argv[1]).readlines()[1:])
                if e[1] == "o")
assert "Hello from the mock provider." in first, first[-400:]
PY
mock_stop 1
pass
