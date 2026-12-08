#!/bin/bash
# SPDX-License-Identifier: MIT
# Debug mode reports every formal async state-machine transition.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start responses_stream.json

run_fyai -d --set api=responses --set display/stream=true \
	--set api_url="$MOCK_URL/v1/responses" -m mock-model "debug states"
assert_status 0
assert_stderr_contains "model step state new -> building"
assert_stderr_contains "model step state building -> request-pending"
assert_stderr_contains "response stream state new -> submitted"
assert_stderr_contains "model step state request-pending -> completed"

mock_stop 1

mock_start responses_stream.json

# An interactive turn logs the transitions of the turn as well. The lines
# are the turns of the session, and the log is on the plain output.
"$FYAI_BIN" -d -k test-key --color off --set api=responses \
	--set display/stream=true \
	--set "api_url=$MOCK_URL/v1/responses" -m mock-model -i \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" <<'IN' || fail "the session failed"
debug turn
IN
assert_stderr_contains "turn state new -> model"
assert_stderr_contains "turn state model -> done"

mock_stop 1
pass
