#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify `/fleet top` in a session: the overview runs in a tile of the
# session with the host `tiles`, the policy opens a question pane for another
# session that waits as a tile of the same session without taking the keys,
# `n` selects the session that waits, and an answer typed in the overview
# reaches the question. The tile gives the keys back when the overview ends:
# the hint of a focused tile goes before the prompt takes the exit.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_supervise.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1

"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'
mock_watch

# The session other waits on a question.
pty_run "$TEST_DIR/other.out" "$FYAI_BIN" -b other -i <<PTY &
timeout: 40
steps:
  - type: Ask me
  - wait-screen: "WHICH-COLOUR?"
    timeout: session
  - wait-screen: "You chose teal."
    timeout: session
PTY
driver=$!

# The session main runs the overview in a tile.
pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY ||
rows: 50
cols: 160
timeout: 40
steps:
  - type: /fleet top
  - wait-screen: "host tiles"
    timeout: session
  - wait-screen: ".:other asks (Colour):"
    timeout: session
  - write: "n"
  - wait-screen: ".:other · waiting"
  - write: "a"
  - wait-screen: "answer .:other:"
  - type: teal-xyz
  - wait-screen: "answered .:other"
    timeout: session
  - write: "q"
  - wait-gone: "Ctrl-Tab/Ctrl-T moves focus"
    timeout: session
  - wait-gone: "host tiles"
    timeout: session
PTY
	fail "the overview in a tile failed: $(tail -c 3000 "$TEST_DIR/main.out")"
wait "$driver" || fail "the answer did not reach the question: $(tail -c 2000 "$TEST_DIR/other.out")"
pass
