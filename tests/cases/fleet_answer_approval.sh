#!/bin/bash
# SPDX-License-Identifier: MIT
# An approval is for a person. The model of session A presents a change of a
# review key, and its review waits in a terminal. The model of session B calls
# `fleet answer` with the number of Accept: the answer is refused, the review
# stays open, and nothing is applied.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_answer_approval.json
export MOCK_KEY=test-key
for kv in api=chat-completions display/stream=false tools=true \
	  "api_url=$MOCK_URL/v1/chat/completions" model=mock-model \
	  'api_key={type: env, value: MOCK_KEY}' fleet/root=true; do
	"$FYAI_BIN" config set "${kv%%=*}" "${kv#*=}" >/dev/null 2>&1 || fail "cannot set ${kv%%=*}"
done
"$FYAI_BIN" branch create victim >/dev/null 2>&1 || fail 'no branch'
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# Session B runs when the review of A is on the screen.
mkfifo "$TEST_DIR/go"
(
	cat "$TEST_DIR/go" >/dev/null
	"$FYAI_BIN" -b main "answer for the other session" >"$TEST_DIR/b.out" 2>&1 || true
	echo finished >"$TEST_DIR/b.done"
) 8<&- &

driver=0
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --remote . -b victim -i <<PTY || driver=$?
timeout: 120
wait_timeout: 40
rows: 50
cols: 160
steps:
  - wait-screen: "\u276f"
  - type: propose a change
  - wait-screen: Reject
    timeout: session
  - touch: $TEST_DIR/go
  - wait-file: $TEST_DIR/b.done
    contains: finished
    timeout: session
  - wait-screen: Reject
  - write: "\r"
  - wait-screen: A finished.
    timeout: session
  - type: /exit
PTY
[ "$driver" -eq 0 ] || fail "the review did not stay open for the person: $(tail -c 2500 "$TEST_DIR/pty.out")"

assert_request 2 '"asks a person for an approval" in r["body"]["messages"][-1]["content"]'
assert_request 3 '"rejected" in r["body"]["messages"][-1]["content"]'
"$FYAI_BIN" -b victim config changes --output json >"$TEST_DIR/changes.json" 2>/dev/null ||
	fail 'cannot read the change log'
! grep -q '"c1"' "$TEST_DIR/changes.json" || fail "a change was applied: $(cat "$TEST_DIR/changes.json")"

mock_stop 4
pass
