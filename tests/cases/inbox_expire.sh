#!/bin/bash
# SPDX-License-Identifier: MIT
# A delivery that waited in the inbox longer than `events.max_age` is not
# delivered: the session that takes the inbox drops it, the lane is not
# blocked (the delivery after it is delivered), a publish passes the fence of
# the lane over it, and a session that starts later does not replay it. The
# model never reads it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start inbox_expire.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}'
	    --set events/max_age=7200)
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
serve_start() {
	"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
		fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
}
serve_start
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

inbox_rows() {
	"$FYAI_BIN" inbox list --output json "$@" stored >"$TEST_DIR/inbox.json" 2>&1 || true
	"$PYTHON" -I - "$TEST_DIR/inbox.json" <<'PY'
import json, sys
try:
    rows = json.load(open(sys.argv[1]))
except ValueError:
    rows = []
for r in rows:
    print(r.get("lane"), r.get("seq", r.get("fence")), r.get("text", ""), sep="|")
PY
}
asked() {
	"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY'
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
print("\n".join(m["content"] for r in reqs for m in r["messages"]
                if m.get("role") == "user" and isinstance(m.get("content"), str)))
PY
}

# One delivery waited 3 hours, the next arrived now: the first is older than
# the 2 hours of the settings.
run_fyai inbox add --received=-3h stored news "old news"
assert_status 0
run_fyai inbox add stored news "fresh news"
assert_status 0
run_fyai session send --wait stored go
assert_status 0
for _ in $(seq 200); do
	asked >"$TEST_DIR/text.out" 2>/dev/null || true
	grep -qx "fresh news" "$TEST_DIR/text.out" && break
	sleep 0.1
done
grep -qx "fresh news" "$TEST_DIR/text.out" ||
	fail "the lane is blocked: the fresh delivery did not arrive: $(cat "$TEST_DIR/text.out")"
! grep -q "old news" "$TEST_DIR/text.out" ||
	fail "the model read the expired delivery: $(cat "$TEST_DIR/text.out")"
# The fence passed it, so the inbox holds nothing and nobody replays it.
for _ in $(seq 100); do
	[ -z "$(inbox_rows)" ] && inbox_rows --fences | grep -qx "news|2|" && break
	sleep 0.1
done
[ -z "$(inbox_rows)" ] || fail "the inbox is not empty: $(inbox_rows)"
inbox_rows --fences | grep -qx "news|2|" ||
	fail "the fence did not pass the expired delivery: $(inbox_rows --fences)"

# An expired delivery alone, with no later one to pass the fence, still passes
# it: the session that takes it publishes, and the lane is done.
run_fyai inbox add --received=-3h stored lonely "lonely old news"
assert_status 0
for _ in $(seq 100); do
	inbox_rows --fences | grep -qx "lonely|1|" && break
	sleep 0.1
done
inbox_rows --fences | grep -qx "lonely|1|" ||
	fail "the fence did not pass the lonely expired delivery: $(inbox_rows) $(inbox_rows --fences)"
[ -z "$(inbox_rows)" ] || fail "the inbox is not empty: $(inbox_rows)"

# A session that starts later does not replay it.
"$FYAI_BIN" serve stop >/dev/null 2>&1 || true
for _ in $(seq 100); do
	[ -S "$TEST_DIR/a/.fyai/unix/remote.sock" ] || break
	sleep 0.1
done
serve_start
run_fyai session send --wait stored again
assert_status 0
asked >"$TEST_DIR/text.out"
! grep -q "old news" "$TEST_DIR/text.out" ||
	fail "an expired delivery came back: $(cat "$TEST_DIR/text.out")"
[ "$(grep -cx "fresh news" "$TEST_DIR/text.out")" -ge 1 ] || fail "lost the fresh delivery"
pass
