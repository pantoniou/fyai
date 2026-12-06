#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify SIGTERM and SIGKILL termination of the complete tool process group.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
fyai_test_scratch
mock_start tool_terminate.json

cat >term-child.sh <<'SH'
if [ "$1" = stubborn ]; then
    trap '' TERM
fi
printf '%s ready\n' "$$" >"$1.pid"
while :; do sleep 1; done
SH

# Keep the client open until both tool processes have exited.
mkfifo "$TMPDIR/check-children"
(
    : <"$TMPDIR/check-children"
    for name in stubborn polite; do
        read -r child ready <"$name.pid"
        if ! "$PYTHON" "$TESTS_DIR/wait_exit.py" "$child" "$((20 * FYAI_TIMEOUT_SCALE))"; then
            echo "$name process $child did not exit" >"$TEST_DIR/children-state"
            exit 1
        fi
    done
    echo exited >"$TEST_DIR/children-state"
) &
checker=$!
fyai_test_on_exit 'if [ -n "${checker:-}" ]; then kill "$checker" 2>/dev/null || true; fi'
fyai_test_on_exit '
    for name in stubborn polite; do
        [ -f "$name.pid" ] || continue
        read -r child ready <"$name.pid"
        if [ "$(ps -p "$child" -o args=)" = "sh $TEST_DIR/term-child.sh $name" ]; then
            kill -KILL "$child" 2>/dev/null || true
        fi
    done'

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set builtin_shell=true --set api=responses \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY' ||
steps:
  - type: run it
  - wait-file: "${TEST_DIR}/stubborn.pid"
    contains: " ready"
  - wait-file: "${TEST_DIR}/polite.pid"
    contains: " ready"
  - wait-screen: "…"
  - write: "\x03"
  - touch: "${TMPDIR}/check-children"
  - wait-file: "${TEST_DIR}/children-state"
    equals: exited
    timeout: session
  - wait-screen: "❯"
PTY
    fail "cancelled tool did not terminate cleanly: $(cat "$TEST_DIR/children-state" 2>/dev/null || true)"
wait "$checker"
checker=

mock_stop 1
pass
