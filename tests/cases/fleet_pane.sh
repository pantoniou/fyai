#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify `fleet pane`: the question view shows the question that a session
# waits on and sends a typed line as its answer, a watch refuses a session
# that is not live, and `fleet top` refuses to start without a terminal.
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

run_fyai fleet top
assert_status 1
assert_stderr_contains "the overview needs a terminal"

SYNC="$HOME/sync"
mkdir -p "$SYNC"
mkfifo "$SYNC/asked"
pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 60
steps:
  - type: Ask me
  - wait-screen: "WHICH-COLOUR?"
    timeout: session
  - touch: "$SYNC/asked"
    timeout: session
  - wait-screen: "You chose teal."
    timeout: session
PTY
driver=$!
read -r _ <"$SYNC/asked" || true

# The server learns the question after the screen shows it: ask until the
# fleet lists it, a bounded number of times.
for _ in $(seq 1 200); do
	"$FYAI_BIN" fleet list --output json >"$TEST_DIR/list.json" 2>/dev/null || true
	grep -qF 'WHICH-COLOUR?' "$TEST_DIR/list.json" && break
done
grep -qF 'WHICH-COLOUR?' "$TEST_DIR/list.json" ||
	fail "the fleet does not list the question: $(cat "$TEST_DIR/list.json")"

set +e
printf 'teal-xyz\n' | "$FYAI_BIN" --color off fleet pane --view question main \
	>"$TEST_DIR/pane.out" 2>"$TEST_DIR/pane.err"
status=$?
set -e
[ "$status" -eq 0 ] || fail "the question pane failed: $(cat "$TEST_DIR/pane.err")"
grep -qF 'main asks (Colour):' "$TEST_DIR/pane.out" ||
	fail "the pane did not show the question: $(cat "$TEST_DIR/pane.out")"
grep -qF '1. red' "$TEST_DIR/pane.out" ||
	fail "the pane did not number the options: $(cat "$TEST_DIR/pane.out")"
grep -qF 'Answered.' "$TEST_DIR/pane.out" ||
	fail "the pane did not answer: $(cat "$TEST_DIR/pane.out") $(cat "$TEST_DIR/pane.err")"
wait "$driver" || fail "the answer did not reach the question: $(tail -c 2000 "$TEST_DIR/main.out")"

# A watch looks at a live session only.
run_fyai fleet pane --view compact nosuch
assert_status 1
assert_stderr_contains "no session '.:nosuch'"
pass
