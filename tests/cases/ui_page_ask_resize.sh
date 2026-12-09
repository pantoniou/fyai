#!/bin/bash
# SPDX-License-Identifier: MIT
# A change of width while a question stands in the input area makes the rows
# of the transcript again. The card of the line that started the turn stays
# one card: the live rows draw it, and the exchange of the view must not
# take it in a second time.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ask_user_multi.json
driver=0
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' || driver=$?
cols: 44
timeout: 20
wait_timeout: 10
steps:
  - type: ask me two things and keep the line long enough to wrap
  - wait: "How wide?"
    timeout: session
  - wait-screen: "(1 of 2)"
  - resize: 100
  - wait-screen: "(1 of 2)"
  - resize: 44
  - wait-screen: "(1 of 2)"
  - write: "\e"
  - wait-screen: Answers received.
PTY
if grep -a -q "needs a libfytimui" "$TEST_DIR/pty.out"; then
    skip "this build has no page support"
fi
[ "$driver" -eq 0 ] || fail "the question was not answered after the resizes"

# The screen before each resize step and at the end shows one card.
for step in 6 8 9; do
    n=$(cast_screen --at "step $step" --text | grep -c "ask me two things" || true)
    [ "$n" -le 1 ] || fail "the card of the line stands $n times before step $step"
done
pass
