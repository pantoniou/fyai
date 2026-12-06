#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify switching between two live sessions via /resume and /detach; the
# server exits once both turns complete.
set -eu
. "$(dirname "$0")/../harness.sh"
fyai_test_setup
fyai_test_scratch
mock_start remote_switch.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1
"$FYAI_BIN" serve --once --daemon >/dev/null 2>&1 || fail "the server did not start"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

park_session() {
    "$PYTHON" - "$FYAI_BIN" "$TEST_DIR" "$FYAI_TIMEOUT_SCALE" "$@" <<'PY'
import json, os, select, subprocess, sys, time
binary, cwd, scale, branch, word = sys.argv[1:]
record = cwd + '/.fyai/unix/remote.sock.live'
def sessions():
    try:
        return json.load(open(record))['sessions']
    except (OSError, ValueError, KeyError):
        return []
def until(test, what):
    deadline = time.monotonic() + 20 * int(scale)
    while not test():
        assert time.monotonic() < deadline, what
        select.select([], [], [], 0.05)
def busy(attached):
    return any(s['branch'] == branch and s['busy'] and s['attached'] == attached
               for s in sessions())
client = subprocess.Popen([binary, '-b', branch, 'remote', 'connect',
                           '--protocol', 'sdk'], cwd=cwd, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
try:
    for value in ({'type': 'control_request', 'request_id': 'init',
                   'request': {'subtype': 'initialize'}},
                  {'type': 'user', 'message': {'role': 'user',
                                               'content': word}}):
        os.write(client.stdin.fileno(), (json.dumps(value) + '\n').encode())
    until(lambda: busy(True), 'no attached busy ' + branch)
finally:
    client.terminate()
    client.communicate(timeout=10)
until(lambda: busy(False), 'no detached busy ' + branch)
PY
}

park_session x/one 'Work one'
mkfifo "$TMPDIR/start-two"
(
    : <"$TMPDIR/start-two"
    park_session x/two 'Work two'
    echo parked >"$TMPDIR/two-state"
) &
starter=$!
fyai_test_on_exit 'if [ -n "${starter:-}" ]; then kill "$starter" 2>/dev/null || true; fi'

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -b x/one remote connect <<'PTY'
ready: "…"
steps:
  - type: /resume
  - wait-screen: "one [current] [live · running]"
  - write: "/two\r"
  - wait-screen: "No matching branches."
  - touch: "${TMPDIR}/start-two"
  - wait-file: "${TMPDIR}/two-state"
    equals: parked
  - wait-screen: "- two [live · running]"
  - write: "\r"
  - wait-gone: "toggle foreign sessions"
    timeout: session
  - wait-screen: "…"
  - touch: "${TEST_DIR}/release-two"
  - wait-screen: "Finished two."
    timeout: session
  - type: /detach
PTY
wait "$starter"
starter=

touch release-one
log=.fyai/logs/serve.log
pid="$(sed -n 's/.*serve\[\([0-9]*\)\]: serving.*/\1/p' "$log" | head -1)"
"$PYTHON" "$(dirname "$0")/../wait_exit.py" "$pid" "$((20 * FYAI_TIMEOUT_SCALE))" ||
    fail "the server did not stop when both turns ended"
mock_stop 2
"$FYAI_BIN" -b x/one export -o one.md >/dev/null 2>&1 || fail "no export of x/one"
grep -q 'Finished one.' one.md || fail "x/one did not finish"
pass
