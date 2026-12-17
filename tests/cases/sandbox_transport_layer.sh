#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the `transport` layer: adding it starts the session again with the
# credential transport, also under the profile `none`. Removing it starts the
# session again too, and neither that nor a later /reload ends the transport,
# which holds the only copy of the key: a prompt is still answered. The next
# run of fyai has no transport.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
# The level of this run is set by the environment under the transport gate.
[ -z "${FYAI_TEST_TRANSPORT:-}" ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start transport_reload.json
# The key comes from the environment, which the transport takes from the session.
export OPENAI_API_KEY=test-key

"$FYAI_BIN" branch create layered >/dev/null 2>&1 || fail 'no branch'
set_key() {
	"$FYAI_BIN" -b layered config set "$1" "$2" >/dev/null 2>&1 || fail "cannot set $1"
}
stored() {
	"$FYAI_BIN" -b layered config get "$1" 2>/dev/null | tr -d "' "
}
set_key api chat-completions
set_key model mock-model
set_key api_url "$MOCK_URL/v1/chat/completions"
set_key display/stream false
set_key sandbox_profile none

# One run of fyai. A restarted session replays what the earlier images showed,
# so a restart is awaited by the recap of the last reply, which only the new
# image prints. Each reply also proves that the key still reaches the provider.
driver=0
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b layered -i <<'PTY' || driver=$?
timeout: 120
wait_timeout: 30
rows: 80
steps:
  - wait-screen: "\u276f"
  - type: /session sandbox layer add transport
  - wait-screen: the session restarted
  - type: first question
  - wait-screen: Reply one.
    timeout: session
  - type: /session
  - wait-screen: "credential transport: level-b"
  - type: /session sandbox layer remove transport
  - wait-screen: "\u21b3 Reply one."
  - type: second question
  - wait-screen: Reply two.
    timeout: session
  - type: /session
  - wait-screen: "the credential transport changes when fyai starts again"
  - type: /reload
  - wait-screen: "\u21b3 Reply two."
  - type: third question
  - wait-screen: Reply three.
    timeout: session
  - type: /exit
PTY
[ "$driver" -eq 0 ] || fail "the session did not finish: $(tail -c 2500 "$TEST_DIR/pty.out")"
[ "$(stored sandbox_layer)" = '[]' ] || fail "stored layers: $(stored sandbox_layer)"
[ "$(stored agent/transport_isolation)" != auto ] || fail 'the layer changed the key'

printf '%s\n' /session /exit |
    "$FYAI_BIN" -b layered --color off -i >"$TEST_DIR/next.out" 2>&1 ||
	fail "the next run failed: $(cat "$TEST_DIR/next.out")"
grep -qF 'credential transport: off' "$TEST_DIR/next.out" ||
	fail "the next run kept the transport: $(cat "$TEST_DIR/next.out")"

assert_request 0 'r["auth"] == "Bearer test-key"'
assert_request 1 'r["auth"] == "Bearer test-key"'
assert_request 2 'r["auth"] == "Bearer test-key"'
mock_stop 3
pass
