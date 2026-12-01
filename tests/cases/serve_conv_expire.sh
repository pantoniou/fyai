#!/bin/bash
# SPDX-License-Identifier: MIT
# A conversation event that waits in the inbox of a busy member longer than
# its kind allows (`max_age`) is not delivered: the member drops it, the
# generator is told `dropped` with the reason `expired`, the lane is not
# blocked (the next event is delivered), the fence passes it so that nothing
# replays it, and the model never reads it. An event that waited, but not
# that long, carries the note of its age.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conv_expire.json
export MOCK_KEY=test-key
export MOCK_ATTACH_MAX_AGE=2 MOCK_ATTACH_STALE=1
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
generator() {
	"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_conv.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
		"$TEST_DIR/gen.log" "$FYAI_TIMEOUT_SCALE" "$@"
}

# The member is busy with the first event, and the second and the third wait.
mock_watch
generator send e1 r1 "slow hello one" send e2 r1 "second hello two" \
	file "$TEST_DIR/go" send e3 r1 "third hello three" \
	ack e1 ack e2 ack e3 >"$TEST_DIR/gen.out" 2>&1 &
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

# It waits past the max_age of its kind (2 s); the third event is new.
sleep 3
touch "$TEST_DIR/go"
for _ in $(seq 100); do
	inbox_rows >"$TEST_DIR/inbox.out"
	grep -q "^conv.slack|3|e3" "$TEST_DIR/inbox.out" && break
	sleep 0.1
done
touch "$TEST_DIR/release-slow"
wait "$gen" || fail "the generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"

[ -z "$(inbox_rows)" ] || fail "the inbox is not empty after the turns: $(inbox_rows)"
[ "$(inbox_rows --fences)" = "conv.slack|3|" ] ||
	fail "the fence did not pass the expired event: $(inbox_rows --fences)"
"$PYTHON" -I - "$TEST_DIR/gen.log" "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events were not delivered as they should"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
acks = {r["ack"]["id"]: r["ack"] for r in rows if "ack" in r}
assert sorted(acks) == ["e1", "e2", "e3"], acks
# The expired event is dropped, with its reason, and has no cursor.
assert acks["e2"].get("dropped") is True and acks["e2"].get("reason") == "expired", acks["e2"]
assert not acks["e2"].get("published") and not acks["e2"].get("cursor"), acks["e2"]
# The others are published as before.
for i in ("e1", "e3"):
    assert acks[i].get("cursor") == i and acks[i]["branch"] == "rooms/r1", acks[i]
    assert not acks[i].get("dropped"), acks[i]
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
text = "\n".join(m["content"] for r in reqs for m in r["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert "second hello two" not in text, text
for want in ("slow hello one", "third hello three"):
    assert want in text, (want, text)
PY
pass
