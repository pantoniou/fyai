#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that fleet.events.trust marks a change of a member as data: the model
# gets the same text, and the note that its sender is not the owner.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_watch.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set tools=true
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
"$FYAI_BIN" config set fleet/root true >/dev/null 2>&1 ||
	fail "cannot make the project a fleet root"
"$FYAI_BIN" config set fleet/events/trust anyone >/dev/null 2>&1 ||
	fail "cannot set the trust of the fleet events"
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the root server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

pty_run "$TEST_DIR/pty1.out" "$FYAI_BIN" -b main -i <<'PTY'
steps:
  - type: Start the work
  - wait-screen: "1. Reject"
    timeout: session
  - write: "\e[B\r"
  - wait-screen: "The member finished."
    timeout: session
PTY
assert_request 3 '"[session '"'"'a:fleet/do-the-work'"'"' idle]\nWork done." in r["body"]["messages"][-1]["content"]'
assert_request 3 '"The sender is not the owner (trust: anyone)" in r["body"]["messages"][-1]["content"]'
pass
