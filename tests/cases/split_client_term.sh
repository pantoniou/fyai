#!/bin/bash
# SPDX-License-Identifier: MIT
# A terminal client that gets SIGTERM while its worker waits for an answer
# closes the channel of the worker. The worker ends its turn, and the frames
# that it can no longer send are no error: it ends with no signal, and the
# client reports no failed send.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ask_user_preview.json
"$FYAI_BIN" serve --daemon >/dev/null 2>&1 || fail "the server did not start"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false --set tools=true \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
exit: {send: false}
steps:
  - type: ask me about the layout
  - wait-screen: "Which layout?"
    timeout: session
  - signal: TERM
PTY
    fail "the client did not end on SIGTERM: $(tail -c 2000 "$TEST_DIR/pty.out")"
if grep -a -q "ended on signal" "$TEST_DIR/pty.out"; then
    fail "the worker ended on a signal: $(grep -a -o 'worker ended on signal[^|]*' "$TEST_DIR/pty.out" | head -1)"
fi
if grep -a -q "cannot send a frame" "$TEST_DIR/pty.out"; then
    fail "the worker reported a send to a client that left"
fi
mock_stop

pass
