#!/bin/bash
# SPDX-License-Identifier: MIT
# The deliveries that a session accepts are in the inbox of the branch with
# the root that stores them, and a turn passes them with the root that
# stores the turn. A session that is killed after it accepted a message, and
# before a turn took it, leaves the message in the inbox: the next session
# of the branch takes it once, before the message that it was started for,
# and numbers that message after it.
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

# The first message starts the session, and the model holds its reply.
mock_watch
run_fyai session send stored slow one
assert_status 0
wait_requests 1
# The second waits behind the turn: it is accepted when a root holds it.
run_fyai session send stored second one
assert_status 0
inbox_texts() {
	"$FYAI_BIN" inbox list --output json "$@" stored >"$TEST_DIR/inbox.json" 2>&1 || true
	"$PYTHON" -I - "$TEST_DIR/inbox.json" <<'PY'
import json, sys
for r in json.load(open(sys.argv[1])):
    print(r.get("lane"), r.get("seq", r.get("fence")), r.get("text", ""), sep="|")
PY
}
inbox_texts >"$TEST_DIR/inbox.out"
grep -q "^agents|2|\[message 'user'\]" "$TEST_DIR/inbox.out" && grep -q "second one" "$TEST_DIR/inbox.out" ||
	fail "the accepted message is not in the inbox: $(cat "$TEST_DIR/inbox.out")"
! grep -q "slow one" "$TEST_DIR/inbox.out" ||
	fail "the message that the turn holds is still in the inbox"
[ "$(inbox_texts --fences)" = "agents|1|" ] ||
	fail "the turn did not pass the first message: $(inbox_texts --fences)"

# The session is lost.
"$FYAI_BIN" fleet list --output json >"$TEST_DIR/fleet.json"
pid=$("$PYTHON" -I - "$TEST_DIR/fleet.json" <<'PY'
import json, sys
print([r for r in json.load(open(sys.argv[1])) if r['branch'] == 'stored'][0]['pid'])
PY
)
kill -9 "$pid"
for _ in $(seq 100); do kill -0 "$pid" 2>/dev/null || break; sleep 0.1; done
inbox_texts >"$TEST_DIR/inbox.out"
grep -q "second one" "$TEST_DIR/inbox.out" ||
	fail "the killed session lost the message: $(cat "$TEST_DIR/inbox.out")"

# The next session takes it once, then the message that started it.
run_fyai session send --wait stored third one
assert_status 0
[ -z "$(inbox_texts)" ] ||
	fail "the inbox is not empty after the turn: $(inbox_texts)"
[ "$(inbox_texts --fences)" = "agents|3|" ] ||
	fail "the fence is not at the third message: $(inbox_texts --fences)"
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the model did not get the messages once, in order"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
last = reqs[-1]["messages"]
text = "\n".join(m["content"] for m in last
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("slow one", "second one", "third one"):
    assert text.count(want) == 1, (want, text)
assert text.index("second one") < text.index("third one"), text
PY
pass
