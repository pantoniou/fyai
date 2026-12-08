#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that /continue resumes the model from an incomplete turn ending in a
# tool result without injecting a new user message. This is the loop, not the
# renderer: the piped lines are the turns, and the output is plain.
set -eu
. "$(dirname "$0")/../harness.sh"
fyai_test_setup
mock_start continue_session.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set max_tool_iterations=1 \
    --set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1
printf 'one line\n' >data.txt

"$FYAI_BIN" -b main -i --color off --set display/markdown=false \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" <<'IN' || fail "fyai failed"
Start the long job
/continue
/continue
IN
mock_stop 2
grep -q "limit of 1" "$TEST_DIR/stdout" "$TEST_DIR/stderr" ||
	fail "the tool loop did not stop at its limit"
assert_stdout_contains "Continued without a message."
grep -q "does not end with a tool result" "$TEST_DIR/stdout" "$TEST_DIR/stderr" ||
	fail "a second /continue was not refused"
assert_request 1 "[m['role'] for m in r['body']['messages']][-2:] == ['assistant', 'tool']"
pass
