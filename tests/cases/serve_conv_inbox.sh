#!/bin/bash
# SPDX-License-Identifier: MIT
# The owner of a conversation commits an event to the inbox of the member's
# branch, in a lane of its own, before the member takes it: the member is
# busy with the first event (the model holds its reply), and the inbox of its
# branch shows the second and the third, in the lane of the source, until a
# turn takes them. That turn takes both and passes the fence of the lane, the
# inbox is empty, the source gets one acknowledgement for each event, in
# order, with its cursor and the branch, and the events reach the model once,
# in order.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conv_inbox.json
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
    print(r.get("lane"), r.get("seq", r.get("fence")), r.get("id", ""),
          r.get("text", "").replace("\n", " "), sep="|")
PY
}

mock_watch
"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_conv.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/gen.log" "$FYAI_TIMEOUT_SCALE" \
	send e1 r1 "slow hello one" ack e1 send e2 r1 "second hello two" \
	send e3 r1 "third hello three" ack e2 ack e3 \
	>"$TEST_DIR/gen.out" 2>&1 &
gen=$!
fyai_test_on_exit "kill $gen 2>/dev/null || true"

# The turn of the first event is stored and the model holds its reply: the
# second event is in the inbox of the member, which is busy, with the text
# that the model will read, and the fence of the lane is at the first.
wait_requests 1
for _ in $(seq 100); do
	inbox_rows >"$TEST_DIR/inbox.out"
	grep -q "^conv.slack|3|e3|" "$TEST_DIR/inbox.out" && break
	sleep 0.1
done
grep -q "^conv.slack|2|e2|\[message 'slack'\] \[event 'slack/message'\] e2" "$TEST_DIR/inbox.out" &&
	grep -q "^conv.slack|3|e3|" "$TEST_DIR/inbox.out" ||
	fail "the events are not in the inbox of the member: $(cat "$TEST_DIR/inbox.out")"
[ "$(inbox_rows --fences)" = "conv.slack|1||" ] ||
	fail "the fence is not at the first event: $(inbox_rows --fences)"

touch "$TEST_DIR/release-slow"
wait "$gen" || fail "the generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"

[ -z "$(inbox_rows)" ] || fail "the inbox is not empty after the turns: $(inbox_rows)"
[ "$(inbox_rows --fences)" = "conv.slack|3||" ] ||
	fail "the fence is not at the third event: $(inbox_rows --fences)"

"$PYTHON" -I - "$TEST_DIR/gen.log" "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events were not delivered once, in order"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
acks = [r["ack"] for r in rows if "ack" in r]
assert [a["id"] for a in acks] == ["e1", "e2", "e3"], acks
assert all(a["branch"] == "rooms/r1" and a["cursor"] == a["id"] for a in acks), acks
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
last = reqs[-1]["messages"]
text = "\n".join(m["content"] for m in last
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("slow hello one", "second hello two", "third hello three"):
    assert text.count(want) == 1, (want, text)
assert text.index("slow hello one") < text.index("second hello two") < \
    text.index("third hello three"), text
PY
pass
