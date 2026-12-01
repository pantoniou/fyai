#!/bin/bash
# SPDX-License-Identifier: MIT
# An event that the owner committed to the inbox of a member is not lost with
# the member, and is not delivered twice with the owner. The member is busy
# with the first event when the second waits in its inbox; it is killed, and
# the generator never sends the event again: the owner asks the server for the
# member again, which starts it, and it takes the event from its inbox once.
# After a restart of the server, a generator that sends an event that a turn
# of the member holds already gets its acknowledgement, and the model does
# not read the event twice.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conv_inbox_kill.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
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
serve_start() {
	"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
		fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
}
serve_start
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
generator() {
	"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_conv.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
		"$TEST_DIR/gen.log" "$FYAI_TIMEOUT_SCALE" "$@"
}

mock_watch
generator send e1 r1 "slow hello one" ack e1 send e2 r1 "second hello two" ack e2 \
	>"$TEST_DIR/gen.out" 2>&1 &
gen=$!
fyai_test_on_exit "kill $gen 2>/dev/null || true"

# The member is busy with the first event, and the second waits in its inbox.
wait_requests 1
for _ in $(seq 100); do
	inbox_rows >"$TEST_DIR/inbox.out"
	grep -q "^conv.slack|2|e2" "$TEST_DIR/inbox.out" && break
	sleep 0.1
done
grep -q "^conv.slack|2|e2" "$TEST_DIR/inbox.out" ||
	fail "the second event is not in the inbox: $(cat "$TEST_DIR/inbox.out")"
pid=$(awk "/started the parked worker [0-9]+ on branch 'rooms\\/r1'/ { print \$(NF-3) }" \
	"$TEST_DIR/a/.fyai/logs/serve.log" | tail -1)
[ -n "$pid" ] || fail "no member on rooms/r1: $(cat "$TEST_DIR/a/.fyai/logs/serve.log")"
kill -9 "$pid"

# Nothing sends the event again: the server starts the member, which takes it.
wait "$gen" || fail "the generator did not get its acknowledgements: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"
[ -z "$(inbox_rows)" ] || fail "the inbox is not empty after the turn: $(inbox_rows)"
[ "$(inbox_rows --fences)" = "conv.slack|2|" ] ||
	fail "the fence is not at the second event: $(inbox_rows --fences)"
grep -c '"id": "e2"' "$TEST_DIR/gen.log" | grep -qx 1 ||
	fail "the second event was acknowledged other than once: $(cat "$TEST_DIR/gen.log")"
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the model did not read the second event once"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
last = reqs[-1]["messages"]
text = "\n".join(m["content"] for m in last
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("slow hello one", "second hello two"):
    assert text.count(want) == 1, (want, text)
PY
nreq=$(wc -l <"$TEST_DIR/requests.jsonl")

# The server restarts. The generator sends the first event again, which a turn
# of the member holds, and a new one: the first is acknowledged and not read
# again.
"$FYAI_BIN" serve stop >/dev/null 2>&1 || true
for _ in $(seq 100); do
	[ -S "$TEST_DIR/a/.fyai/unix/remote.sock" ] || break
	sleep 0.1
done
serve_start
rm -f "$TEST_DIR/gen.log"
generator send e1 r1 "slow hello one" ack e1 send e3 r1 "third hello three" ack e3 \
	>"$TEST_DIR/gen.out" 2>&1 ||
	fail "the second generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"
# The request of the third event is recorded: read the log only after it.
wait_requests $((nreq + 1))
"$PYTHON" -I - "$TEST_DIR/gen.log" "$TEST_DIR/requests.jsonl" "$nreq" <<'PY' || fail "the resent event was read again"
import json, sys
acks = [json.loads(l)["ack"] for l in open(sys.argv[1]) if '"ack"' in l]
assert [a["id"] for a in acks] == ["e1", "e3"], acks
assert all(a["branch"] == "rooms/r1" for a in acks), acks
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])][int(sys.argv[3]):]
assert len(reqs) == 1, len(reqs)
text = "\n".join(m["content"] for m in reqs[0]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert text.count("slow hello one") == 1, text
assert text.count("third hello three") == 1, text
PY
pass
