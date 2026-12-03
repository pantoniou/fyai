#!/bin/bash
# SPDX-License-Identifier: MIT
# The preview of the resume picker is headed with the name of the session as
# it is: the rendered rows hold no Markdown escape such as `session\/demo`.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_basic.json
run_fyai -b session/demo --set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" \
	--set display/stream=false -k test-key -m mock-model "say hello"
assert_status 0
mock_stop 1

pty_run "$TEST_DIR/pick.out" \
	"$FYAI_BIN" -k test-key -m mock-model \
		--set display/branch_preview=bottom resume <<PTY ||
rows: 30
cols: 100
ready: toggle foreign sessions
steps:
  - wait: toggle foreign sessions
    timeout: session
  - wait-screen: "· main ·"
  - write: "\e[B"
  - frame: 2
  - write: "\e[B"
  - wait-screen: "demo · session end"
  - snapshot: $TEST_DIR/heading.txt
  - write: "\e\x00"
  - wait-gone: toggle foreign sessions
PTY
	fail "the picker did not show the preview: $(tail -c 2000 "$TEST_DIR/pick.out")"
grep -aqF 'session/demo' "$TEST_DIR/heading.txt" ||
	fail "the preview is not headed with session/demo"
if grep -aqF 'session\/demo' "$TEST_DIR/heading.txt"; then
	fail "the preview heading holds a Markdown escape"
fi

pass
