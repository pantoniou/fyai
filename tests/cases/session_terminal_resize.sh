#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a terminal that attaches to a program at another size than the
# one it started at is told to drop the scroll region: a program sets the
# region for its first size, and a pane that is resized has no event to say
# that the region is gone, which leaves a blank area below the program.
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

SYNC="$HOME/sync"
mkdir -p "$SYNC"
mkfifo "$SYNC/started"
DONE="$SYNC/done"

pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 40
steps:
  - type: "!printf '\\\\033[1;5r'; read line; echo got-\$line"
  - wait-screen: "bang"
    timeout: session
  - touch: "$SYNC/started"
    timeout: session
  - wait-file: "$DONE"
    contains: ok
    timeout: session
  - write: "\x1d"
PTY
driver=$!
read -r _ <"$SYNC/started" || true

# The attach is larger than the 24 rows that the program started with.
pty_run "$TEST_DIR/attach.out" "$FYAI_BIN" -b main session terminal bang-1 <<PTY ||
timeout: 30
rows: 40
cols: 100
ready: "\e[2J"
exit:
  send: false
steps:
  - wait: "\e[r"
    timeout: session
  - type: x
  - signal: TERM
PTY
	fail "the attach failed: $(tail -c 2000 "$TEST_DIR/attach.out")"
echo ok >"$DONE"
wait "$driver" || fail "the session failed: $(tail -c 3000 "$TEST_DIR/main.out")"
pass
