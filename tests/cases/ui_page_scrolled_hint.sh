#!/bin/bash
# SPDX-License-Identifier: MIT
# A fullscreen view that stands back from the end of the transcript says so in
# a row above the input. A click on the row, and typing, take the view to the
# end, and the row goes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_basic_twice.json
driver=0
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
rows: 13
cols: 100
timeout: 20
wait_timeout: 10
steps:
  - type: first question
  - wait: Hello
    timeout: session
  - type: second question
  - wait-screen: second question
  - write: "\e[5~"
  - wait-screen: scrolled
  - click: "scrolled"
  - wait-gone: scrolled
  - write: "\e[5~"
  - wait-screen: scrolled
  - write: "x"
  - wait-gone: scrolled
  - write: "\x7f"
  - write: "\x04"
PTY
    driver=$?
if grep -a -q "needs a libfytimui" "$TEST_DIR/pty.out" 2>/dev/null; then
    skip "this build has no page support"
fi
[ "$driver" -eq 0 ] || fail "the scrolled-back row did not come and go"
mock_stop 2
pass
