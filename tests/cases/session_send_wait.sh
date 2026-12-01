#!/bin/bash
# SPDX-License-Identifier: MIT
# `session send` delivers through the server with an acknowledgement: with
# --wait it returns once the session has published the turn that holds the
# message. A stored session that no process runs starts at the server, and
# gets the text as `[message 'FROM']`, as a live one does.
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
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# The stored session starts, and the command waits for its publish.
run_fyai session send --wait stored Hello there
assert_status 0
grep -q "published in" "$TEST_DIR/stdout" && ! grep -q "sent to" "$TEST_DIR/stdout" ||
	fail "send --wait did not report the publish: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"
grep -q "send to the worker .* on branch 'stored', which it started; waits for the publish" \
	.fyai/logs/serve.log || fail "the server did not start it: $(cat .fyai/logs/serve.log)"
"$FYAI_BIN" fleet read stored >"$TEST_DIR/read.out" 2>&1
grep -q "Hello there" "$TEST_DIR/read.out" ||
	fail "the turn is not published: $(cat "$TEST_DIR/read.out")"

# Without --wait it returns when the message is queued.
run_fyai session send stored Once more
assert_status 0
grep -q "sent to" "$TEST_DIR/stdout" && ! grep -q "published in" "$TEST_DIR/stdout" ||
	fail "send did not report: $(cat "$TEST_DIR/stdout")"

# A branch that is not stored starts nothing.
run_fyai session send nosuch Hello
assert_status_nonzero

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the messages"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
texts = ["\n".join(m["content"] for m in r["messages"]
                   if m.get("role") == "user" and isinstance(m.get("content"), str))
         for r in reqs]
assert any("[message 'user']\nHello there" in t for t in texts), texts
PY
pass
