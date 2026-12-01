#!/bin/bash
# SPDX-License-Identifier: MIT
# A conversation event that waits in the inbox of a busy member longer than
# the `stale` of its kind reaches the model with the note of its age in its
# header, written by fyai. The `max_age` of its kind outranks the settings:
# the settings would drop the event after a second, its kind keeps it for an
# hour, and the event is delivered.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conv_inbox.json
export MOCK_KEY=test-key
# The first event must not be stale when it reaches the model, on a slow
# runner too: the stale limit follows the timeout scale of the host.
stale=$((2 * FYAI_TIMEOUT_SCALE))
export MOCK_ATTACH_STALE=$stale MOCK_ATTACH_MAX_AGE=3600
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}'
	    --set events/max_age=1)
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create template >/dev/null 2>&1) ||
	fail "cannot make the project and its template"

cat >"$TEST_DIR/serve.yaml" <<YAML
sources:
  slack:
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

inbox_rows() {
	"$FYAI_BIN" inbox list --output json "$@" rooms/r1 >"$TEST_DIR/inbox.json" 2>&1 || true
	"$PYTHON" -I - "$TEST_DIR/inbox.json" <<'PY'
import json, sys
try:
    rows = json.load(open(sys.argv[1]))
except ValueError:
    rows = []
for r in rows:
    print(r.get("lane"), r.get("seq", r.get("fence")), r.get("id", ""), sep="|")
PY
}
mock_watch
"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_conv.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/gen.log" "$FYAI_TIMEOUT_SCALE" \
	send e1 r1 "slow hello one" send e2 r1 "second hello two" \
	ack e1 ack e2 >"$TEST_DIR/gen.out" 2>&1 &
gen=$!
fyai_test_on_exit "kill $gen 2>/dev/null || true"
wait_requests 1
for _ in $(seq 100); do
	inbox_rows >"$TEST_DIR/inbox.out"
	grep -q "^conv.slack|2|e2" "$TEST_DIR/inbox.out" && break
	sleep 0.1
done
grep -q "^conv.slack|2|e2" "$TEST_DIR/inbox.out" ||
	fail "the second event is not in the inbox: $(cat "$TEST_DIR/inbox.out")"
sleep $((stale + 1))
touch "$TEST_DIR/release-slow"
wait "$gen" || fail "the generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"
# An acknowledgement says that a root stores the turn that holds the event,
# which is before the model reads it: the request of the second event may
# not be recorded yet. Read the log after it.
wait_requests 2
"$PYTHON" -I - "$TEST_DIR/gen.log" "$TEST_DIR/requests.jsonl" <<'PY' || fail "the event has no note of its age"
import json, re, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
acks = {r["ack"]["id"]: r["ack"] for r in rows if "ack" in r}
# The kind outranks the settings (1 s): delivered, published, with its cursor.
assert acks["e2"].get("cursor") == "e2" and not acks["e2"].get("dropped"), acks
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
text = "\n".join(m["content"] for r in reqs for m in r["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert re.search(r"\[message 'slack'\] \(received [0-9]+ s ago\)\n\[event 'slack/message'\] e2", text), text
# The first event did not wait.
assert "[message 'slack']\n[event 'slack/message'] e1" in text, text
PY
pass
