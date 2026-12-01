#!/bin/bash
# SPDX-License-Identifier: MIT
# A second writer adds a delivery to the inbox of a branch whose session is
# idle: the session follows its branch, queues the delivery and takes a turn
# for it, with no message to wake it. The turn passes the fence of the lane,
# and the lanes of two writers number their deliveries apart.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start inbox_replay.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

inbox_rows() {
	"$FYAI_BIN" inbox list --output json "$@" stored >"$TEST_DIR/inbox.json" 2>&1 || true
	"$PYTHON" -I - "$TEST_DIR/inbox.json" <<'PY'
import json, sys
for r in json.load(open(sys.argv[1])):
    print(r.get("lane"), r.get("seq", r.get("fence")), sep="|")
PY
}

# The session starts and goes idle.
mock_watch
run_fyai session send --wait stored hello
assert_status 0
wait_requests 1

# Two writers add to the inbox of the idle session, in two lanes.
run_fyai inbox add stored cli wake up from the cli
assert_status 0
run_fyai inbox add stored other wake up from other
assert_status 0
wait_requests 3
for _ in $(seq 100); do
	[ -z "$(inbox_rows)" ] && [ "$(inbox_rows --fences | sort | tr '\n' ' ')" = "agents|1 cli|1 other|1 " ] && break
	sleep 0.1
done
[ -z "$(inbox_rows)" ] ||
	fail "the inbox is not empty after the turns: $(inbox_rows)"
[ "$(inbox_rows --fences | sort | tr '\n' ' ')" = "agents|1 cli|1 other|1 " ] ||
	fail "each lane has its own fence: $(inbox_rows --fences)"

# The numbers go on after the fence, lane by lane.
run_fyai inbox add stored cli once more
assert_status 0
grep -q "added delivery 2 of cli to stored" "$TEST_DIR/stdout" ||
	fail "the next number of the lane is not 2: $(cat "$TEST_DIR/stdout")"

# The turns record the fences they pass.
"$FYAI_BIN" -b stored dump anchors >"$TEST_DIR/dump.yaml" 2>&1
grep -q "fence:" "$TEST_DIR/dump.yaml" ||
	fail "no turn records a fence: $(head -c 600 "$TEST_DIR/dump.yaml")"
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the model did not get each delivery once"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
last = "\n".join(m["content"] for m in reqs[-1]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("wake up from the cli", "wake up from other"):
    assert last.count(want) == 1, (want, last)
PY
pass
