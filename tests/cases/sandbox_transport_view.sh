#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the `transport` layer in a session that runs in a view. An image inside
# the view cannot start the transport, so the restart for the new layer and a
# later /reload keep the session running without one. The next run of fyai
# starts the transport.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
[ -z "${FYAI_TEST_TRANSPORT:-}" ] || exit 77
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unshare -Urnm true 2>/dev/null || exit 77
# The scratch directory of a view must lie outside the project.
fyai_test_scratch
mock_start transport_reload.json
export OPENAI_API_KEY=test-key

"$FYAI_BIN" branch create layered >/dev/null 2>&1 || fail 'no branch'
set_key() {
	"$FYAI_BIN" -b layered config set "$1" "$2" >/dev/null 2>&1 || fail "cannot set $1"
}
set_key view/ignore '["home","tmp","port","served","mock.log","requests.jsonl","pty.out","next.out","recordings"]'
set_key api chat-completions
set_key model mock-model
set_key api_url "$MOCK_URL/v1/chat/completions"
set_key display/stream false
set_key sandbox_profile lockdown
set_key view/isolate_session true

# A restart is awaited by the recap of the last reply, which only the new image
# prints. Each reply proves that the session still works.
driver=0
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -b layered -i <<'PTY' || driver=$?
timeout: 120
wait_timeout: 30
steps:
  - wait-screen: "\u276f"
  - type: first question
  - wait-screen: Reply one.
    timeout: session
  - type: /session sandbox layer add transport
  - wait-screen: "\u21b3 Reply one."
  - type: second question
  - wait-screen: Reply two.
    timeout: session
  - type: /reload
  - wait-screen: "\u21b3 Reply two."
  - type: third question
  - wait-screen: Reply three.
    timeout: session
  - type: /exit
PTY
[ "$driver" -eq 0 ] || fail "the session did not finish: $(tail -c 2500 "$TEST_DIR/pty.out")"

printf '%s\n' /session /exit |
    "$FYAI_BIN" -b layered --color off -i >"$TEST_DIR/next.out" 2>&1 ||
	fail "the next run failed: $(cat "$TEST_DIR/next.out")"
grep -qF 'credential transport: level-b' "$TEST_DIR/next.out" ||
	fail "the next run has no transport: $(cat "$TEST_DIR/next.out")"
grep -qF 'session view: session' "$TEST_DIR/next.out" ||
	fail "the next run is not in a view: $(cat "$TEST_DIR/next.out")"

for work in .fyai/views/*/work/work; do
	[ ! -d "$work" ] || chmod u+rwx "$work"
done

mock_stop 3
pass
