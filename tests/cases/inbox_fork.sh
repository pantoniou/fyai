#!/bin/bash
# SPDX-License-Identifier: MIT
# A branch that forks another starts with no deliveries and no fences of
# its start point: what waits for the model on the first branch does not
# replay on the second.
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

run_fyai inbox add stored cli waits
assert_status 0
"$FYAI_BIN" inbox list --output json stored >"$TEST_DIR/one.json" 2>&1
grep -q '"waits"' "$TEST_DIR/one.json" || fail "the delivery is not in the inbox: $(cat "$TEST_DIR/one.json")"

"$FYAI_BIN" branch create copy stored >/dev/null 2>&1 || fail "cannot fork the branch"
"$FYAI_BIN" inbox list --output json copy >"$TEST_DIR/two.json" 2>&1
[ "$(tr -d ' \n' <"$TEST_DIR/two.json")" = "[]" ] ||
	fail "the fork has the deliveries of its start: $(cat "$TEST_DIR/two.json")"
"$FYAI_BIN" inbox list --fences --output json copy >"$TEST_DIR/three.json" 2>&1
[ "$(tr -d ' \n' <"$TEST_DIR/three.json")" = "[]" ] ||
	fail "the fork has the fences of its start: $(cat "$TEST_DIR/three.json")"
# The first branch keeps what waits.
"$FYAI_BIN" inbox list --output json stored >"$TEST_DIR/one.json" 2>&1
grep -q '"waits"' "$TEST_DIR/one.json" || fail "the start point lost its delivery"
pass
