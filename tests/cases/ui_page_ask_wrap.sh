#!/bin/bash
# SPDX-License-Identifier: MIT
# A label or a description that is longer than the window breaks into rows,
# and every row of the option under the cursor keeps the bar of the
# selection. The input area takes as many rows as the question has.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ask_user_wrap.json
driver=0
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' || driver=$?
cols: 50
timeout: 20
wait_timeout: 10
steps:
  - type: ask me something with a long question
  - wait: "Which build"
    timeout: session
  - wait-screen: "less debug info"
  - write: "\e"
  - wait-screen: Answers received.
PTY
if grep -a -q "needs a libfytimui" "$TEST_DIR/pty.out"; then
    skip "this build has no page support"
fi
[ "$driver" -eq 0 ] || fail "the question was not answered"
# The bar stands on the continuation of the label and on the rows of the
# description of the option under the cursor, not on the other option.
# The text of the question goes on under itself, not at the edge.
cast_grep "         for the next round of testing?"
cast_grep "▌    enough to wrap onto a second row"
cast_grep "▌    users run, but less debug info"
cast_grep "▌    assertions."
cast_grep_not "▌    easier diagnosis"
pass
