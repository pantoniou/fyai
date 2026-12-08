#!/bin/bash
# SPDX-License-Identifier: MIT
# display/screen is primary or fullscreen: inline is no value any more. A run
# whose output is not a terminal opens no UI whichever screen is set, and
# prints its reply as plain text.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

run_fyai config set display/screen inline
assert_status_nonzero

run_fyai config set display/screen primary
assert_status 0
run_fyai config get display/screen
assert_status 0
assert_stdout_contains "primary"

run_fyai config set display/screen fullscreen
assert_status 0

mock_start chat_basic_twice.json
for screen in fullscreen primary; do
	run_fyai --set api=chat-completions \
		--set "api_url=$MOCK_URL/v1/chat/completions" \
		--set display/stream=false --set "display/screen=$screen" \
		-k test-key -m mock-model "hello"
	assert_status 0
	assert_stdout_contains "from the mock provider."
	# No UI: no alternate screen, no cursor addressing.
	if grep -aq $'\x1b\[?1049h' "$TEST_DIR/stdout" ||
	   grep -aq $'\x1b\[[0-9]*;[0-9]*H' "$TEST_DIR/stdout"; then
		fail "a run without a terminal drew a UI on the $screen screen"
	fi
done
pass
