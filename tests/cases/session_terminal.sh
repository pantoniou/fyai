#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify `session terminal`: a second terminal shows a bang command that runs
# in a session, types into it and sees its output, takes the status of the
# program when it ends, and closes the program when a SIGTERM ends it,
# as the pane of a terminal manager closes. It refuses an unknown terminal.
# The attach writes the bytes of the program as they are, with no frames of
# its own, so its steps read the capture, not the window of the driver.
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
mkfifo "$SYNC/started" "$SYNC/second"
DONE="$SYNC/done"

# The session main runs two bang commands, one after the other: the first
# ends with a status, the second waits until the attach closes its terminal.
pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 40
steps:
  - type: "!read line; echo got-\$line; exit 3"
  - wait-screen: "bang"
    timeout: session
  - touch: "$SYNC/started"
    timeout: session
  - wait-screen: "got-typed-there"
    timeout: session
  - write: "\x1d"
  - type: "!cat"
  - wait-screen: "bang-2"
    timeout: session
  - touch: "$SYNC/second"
    timeout: session
  - wait-file: "$DONE"
    contains: ok
    timeout: session
  - write: "\x1d"
PTY
driver=$!
read -r _ <"$SYNC/started" || true

# A terminal that the session does not have.
run_fyai -b main session terminal bang-99
assert_status 1
assert_stderr_contains "has no terminal session 'bang-99'"

# The first command: its output shows here, a line typed here reaches it,
# and its status is the status of the attach.
pty_run "$TEST_DIR/attach1.out" "$FYAI_BIN" -b main session terminal bang-1 <<PTY ||
timeout: 30
ready: "\e[2J"
exit:
  status: 3
  send: false
steps:
  - type: typed-there
  - wait: "got-typed-there"
    timeout: session
PTY
	fail "the first attach failed: $(tail -c 2000 "$TEST_DIR/attach1.out")"

read -r _ <"$SYNC/second" || true
# The second: a SIGTERM of the attach, as when its pane closes, closes cat.
pty_run "$TEST_DIR/attach2.out" "$FYAI_BIN" -b main session terminal bang-2 <<PTY ||
timeout: 30
ready: "\e[2J"
exit:
  send: false
steps:
  - type: echo-me
  - wait-count: "echo-me"
    count: 2
    timeout: session
  - signal: TERM
PTY
	fail "the second attach failed: $(tail -c 2000 "$TEST_DIR/attach2.out")"
# cat ended with the hangup of its terminal: an attach now finds it ended and
# takes its status at once.
run_fyai -b main session terminal bang-2
assert_status 129
echo ok >"$DONE"
wait "$driver" || fail "the session failed: $(tail -c 3000 "$TEST_DIR/main.out")"
pass
