#!/bin/bash
# SPDX-License-Identifier: MIT
# A message of the client that drives a session over the Agent SDK protocol
# (fyai_message) is an event of the source `agents` with the principal
# `supervisor`: with no setting the model reads what it always read, a route
# of `agents.events` that drops it answers the request with the reason, and
# `principals` can distrust it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
printf 'hello\n' > notes.txt
export MOCK_KEY=test-key
mock_start agents_supervisor.json
mock_stop_quiet
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
	--set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
	--set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1 ||
	fail "configure the project"

# One SDK session: send the messages of the file `messages` (JSON lines of
# {text, from}) and print what each request answered.
cat > "$TEST_DIR/drive.py" <<'PYEOF'
import json, os, select, subprocess, sys, time

binary, cwd, scale = sys.argv[1], sys.argv[2], int(sys.argv[3])
messages = [json.loads(l) for l in open(sys.argv[4])]
# An SDK client that drives a session through the server: its worker takes a
# message that arrives while it is idle as the start of a turn.
proc = subprocess.Popen([binary, "-b", sys.argv[5], "remote", "connect",
                         "--protocol", "sdk"], cwd=cwd, stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        bufsize=0)

def send(frame):
    proc.stdin.write((json.dumps(frame) + "\n").encode())
    proc.stdin.flush()

def recv(timeout=20):
    deadline = time.monotonic() + timeout * scale
    data = bytearray()
    while time.monotonic() < deadline:
        if not select.select([proc.stdout], [], [],
                             max(0, deadline - time.monotonic()))[0]:
            break
        ch = os.read(proc.stdout.fileno(), 1)
        if not ch:
            raise AssertionError("closed: " + proc.stderr.read().decode())
        if ch == b"\n":
            return json.loads(data)
        data.extend(ch)
    raise AssertionError("timed out: " + repr(data))

def until(pred):
    while True:
        frame = recv()
        if pred(frame):
            return frame

send({"type": "control_request", "request_id": "init",
      "request": {"subtype": "initialize"}})
until(lambda f: f["type"] == "control_response")
for i, m in enumerate(messages):
    rid = "m%d" % i
    send({"type": "control_request", "request_id": rid,
          "request": {"subtype": "fyai_message", "text": m["text"],
                      "from": m.get("from", "")}})
    reply = until(lambda f: f["type"] == "control_response" and
                  f["response"]["request_id"] == rid)["response"]
    if reply["subtype"] == "success":
        print("ok", i)
        # The turn is not an answer to a request of the client: it ends
        # with the reply of the model.
        until(lambda f: "The notes say hello." in json.dumps(f))
    else:
        print("refused", i, reply["error"])
proc.stdin.close()
proc.wait(timeout=10 * scale)
PYEOF

"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# A branch holds the configuration of the project from when it was made, so
# each drive uses a branch of its own, made after the setting.
drive() {
	driven=$((${driven:-0} + 1))
	printf '%s\n' "$@" > "$TEST_DIR/messages"
	mock_start agents_supervisor.json
	"$FYAI_BIN" --set "api_url=$MOCK_URL/v1/chat/completions" >/dev/null 2>&1 ||
		fail "point the project at the mock"
	"$PYTHON" "$TEST_DIR/drive.py" "$FYAI_BIN" "$TEST_DIR" \
		"$FYAI_TIMEOUT_SCALE" "$TEST_DIR/messages" "sup$driven" ||
		fail "the SDK session failed"
}

# No setting: the model reads the message as it always did.
drive '{"text": "build the thing", "from": "boss"}' >"$TEST_DIR/drive.out"
out="$(cat "$TEST_DIR/drive.out")"
[ "$out" = "ok 0" ] || fail "no setting: $out"
mock_stop 2
assert_request 1 'any("[message '"'"'boss'"'"']\nbuild the thing" in str(m.get("content")) for m in r["body"]["messages"])'
assert_request 1 'not any("not the owner" in str(m.get("content")) for m in r["body"]["messages"])'

# A route that drops what the supervisor sends: the request is refused with
# the reason, and the model never sees it.
"$FYAI_BIN" config set agents/events/route \
	'[{when: {properties: {principal: {const: supervisor}}}, do: drop}]' \
	>/dev/null 2>&1 || fail "set the route"
drive '{"text": "secret plan", "from": "boss"}' >"$TEST_DIR/drive.out"
out="$(cat "$TEST_DIR/drive.out")"
case "$out" in
"refused 0 "*"dropped by a route of agents.events"*) ;;
*) fail "the drop was not reported: $out" ;;
esac
mock_stop 0
[ ! -s "$TEST_DIR/requests.jsonl" ] ||
	fail "the model got a message that a route dropped"

# principals can distrust the supervisor: the model gets the note.
"$FYAI_BIN" config unset agents/events/route >/dev/null 2>&1 || true
"$FYAI_BIN" config set agents/events '{principals: {supervisor: anyone}}' \
	>/dev/null 2>&1 || fail "set the principals"
drive '{"text": "do it", "from": "boss"}' >"$TEST_DIR/drive.out"
out="$(cat "$TEST_DIR/drive.out")"
[ "$out" = "ok 0" ] || fail "trust: $out"
mock_stop 2
assert_request 1 'any("not the owner (trust: anyone)" in str(m.get("content")) for m in r["body"]["messages"])'
