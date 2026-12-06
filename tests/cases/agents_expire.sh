#!/bin/bash
# SPDX-License-Identifier: MIT
# A message that a session sends to a busy session waits in its queue. If it
# waits longer than `events.max_age`, it is not delivered: the model never
# reads it, the sender that waits for it is told that it expired (a refusal
# with the reason, not a hang), and the lane is not blocked: a message sent
# after it is delivered.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agents_expire.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}'
	    --set events/max_age=2)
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
# The second waits behind the turn, and its sender waits for it.
"$FYAI_BIN" session send --wait stored second one >"$TEST_DIR/wait.out" 2>&1 &
waiter=$!
fyai_test_on_exit "kill $waiter 2>/dev/null || true"
sleep 4
touch "$TEST_DIR/release-slow"
status=0
wait "$waiter" || status=$?
[ "$status" -ne 0 ] || fail "the sender of the expired message got no refusal: $(cat "$TEST_DIR/wait.out")"
grep -q "expired" "$TEST_DIR/wait.out" ||
	fail "the refusal does not say that the message expired: $(cat "$TEST_DIR/wait.out")"

# The lane is not blocked: a message sent after it is delivered.
run_fyai session send --wait stored third one
assert_status 0
wait_requests 2
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the model read the expired message, or missed the others"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert "second one" not in text, text
for want in ("slow one", "third one"):
    assert text.count(want) >= 1, (want, text)
PY
pass
