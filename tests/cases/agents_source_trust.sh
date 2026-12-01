#!/bin/bash
# SPDX-License-Identifier: MIT
# The messages of the source `agents` keep their text with no setting: the
# model reads `[message 'FROM']` and the sender is the owner's. With
# agents.events.principals a sender can be marked as data, and the model is
# told so; a session that sends the message is `.:BRANCH`, any other client
# `user`. --wait still returns when the turn is published.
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
# One branch before the setting, one after: a branch has the settings that
# its parent had when it was made.
"$FYAI_BIN" branch create plain >/dev/null 2>&1 || fail "cannot make the branch"
"$FYAI_BIN" config set agents/events/principals '{user: anyone}' >/dev/null 2>&1 ||
	fail "cannot set the principals"
"$FYAI_BIN" branch create marked >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b plain Be plain
assert_status 0
run_fyai -b marked Be marked
assert_status 0
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

mock_watch
run_fyai session send --wait plain Hello plain
assert_status 0
grep -q "published in" "$TEST_DIR/stdout" ||
	fail "send --wait did not report the publish: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"
run_fyai session send --wait marked Hello marked
assert_status 0
grep -q "published in" "$TEST_DIR/stdout" ||
	fail "send --wait did not report the publish: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"

# --wait returns when a root stores the turn that holds the message, which is
# before the model reads it: wait for the request of each message.
wait_requests 2
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the messages are not as expected"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
texts = ["\n".join(m["content"] for m in r["messages"]
                   if m.get("role") == "user" and isinstance(m.get("content"), str))
         for r in reqs]
plain = [t for t in texts if "Hello plain" in t]
marked = [t for t in texts if "Hello marked" in t]
assert plain and marked, texts
# With no setting: the text as it has always been, and no note.
assert "[message 'user']\nHello plain" in plain[0], plain[0]
assert "not the owner" not in plain[0], plain[0]
# With the user marked as anyone: the same text, and the note after it.
assert "[message 'user']\nHello marked" in marked[0], marked[0]
assert "The sender is not the owner (trust: anyone)" in marked[0], marked[0]
PY
pass
