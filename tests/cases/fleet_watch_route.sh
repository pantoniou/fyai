#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a route of fleet.events drops a change of a member: the fleet
# panel shows it, and the model never hears of it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_watch_route.json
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
"$FYAI_BIN" config set fleet/events/route \
	'[{when: {properties: {data: {properties: {state: {const: idle}}}}}, do: drop}]' \
	>/dev/null 2>&1 || fail "cannot set the route of the fleet events"
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the root server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# The change is dropped, but the panel shows it; the next turn of the model,
# which would carry a change that waits, has none.
pty_run "$TEST_DIR/pty1.out" "$FYAI_BIN" -b main -i <<'PTY'
steps:
  - type: Start the work
  - wait-screen: "1. Reject"
    timeout: session
  - write: "\e[B\r"
  - wait-screen: "a:fleet/do-the-work · idle — Work done."
    timeout: session
  - type: Are you there
  - wait-screen: "Yes."
    timeout: session
PTY
assert_no_request '"[session" in json.dumps(r["body"]["messages"])'
pass
