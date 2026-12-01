#!/bin/bash
# SPDX-License-Identifier: MIT
# A session that the server started for a message that is still to come is not
# reaped as idle until the message is here: a root that listens to a member
# before it sends starts it, attaches, and sends, and the idle limit may pass
# in between. Before, the member ended first, the send started another one,
# and the root listened to the one that had ended: the reply was lost.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start session_send_wait.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
"$FYAI_BIN" branch create held >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b held Be held
assert_status 0
printf 'serve:\n  idle_ms: 300\n' >"$TEST_DIR/serve.yaml"
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b main serve --daemon \
	>"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# Start the stored session and send nothing, as a root does before it listens.
"$PYTHON" -I - "$TEST_DIR/a/.fyai/unix/remote.sock" <<'PY' || fail "the session did not start"
import json, socket, sys
s = socket.socket(socket.AF_UNIX)
s.settimeout(30)
s.connect(sys.argv[1])
buf = b""
def ask(rid, **req):
    global buf
    s.sendall((json.dumps({"type": "control_request", "request_id": rid,
                           "request": req}) + "\n").encode())
    while True:
        while b"\n" not in buf:
            chunk = s.recv(4096)
            assert chunk, "the server closed"
            buf += chunk
        line, buf = buf.split(b"\n", 1)
        f = json.loads(line)
        if f.get("type") == "control_response" and \
                f["response"]["request_id"] == rid:
            return f["response"]
r = ask("1", subtype="fyai_hello", version="x", protocol=1, features=[])
assert r["subtype"] == "success", r
r = ask("2", subtype="fyai_session_send", branch="held", start=True,
        start_only=True)
assert r["subtype"] == "success", r
PY

worker_up() {
	"$FYAI_BIN" serve status 2>/dev/null | grep -q "branch: held"
}
worker_up || fail "the session did not start: $(cat .fyai/logs/serve.log)"
# The idle limit is 300 ms: well over it passes, and the session is still there.
sleep $((3 * FYAI_TIMEOUT_SCALE))
worker_up || fail "the session was reaped before its message: $(cat .fyai/logs/serve.log)"

# The message comes: the session takes it, and goes idle as any other does.
run_fyai session send --wait held Hello there
assert_status 0
grep -q "published in" "$TEST_DIR/stdout" ||
	fail "send --wait did not report the publish: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"
# The wait for the message is over: the idle limit applies again, far sooner
# than the time that the session waited for the message.
for _ in $(seq $((100 * FYAI_TIMEOUT_SCALE))); do
	worker_up || break
	sleep 0.1
done
! worker_up || fail "the session was kept after its message: $(cat .fyai/logs/serve.log)"
pass
