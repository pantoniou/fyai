#!/bin/bash
# SPDX-License-Identifier: MIT
# /recall names the words that the conversation does not hold, lists the turn
# that holds them otherwise, and shows a turn by its number.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_basic_twice.json

set +e
"$FYAI_BIN" -k test-key -b main --color off --set display/markdown=false \
	--set display/stream=false --set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" <<'EOF'
remember the word xyzzy
/recall --scope all xyzzy
/recall plugh
/recall --turn 0
/recall --turn 5
/recall --turn 0 xyzzy
EOF
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "plugh not found"
assert_stdout_contains "xyzzy"
assert_stdout_not_contains "xyzzy not found"
assert_stdout_not_contains "nothing holds"
# --turn shows the turn that a search found, and says when there is none.
assert_stdout_contains "turn 0 · current"
assert_stdout_contains "Hello from the mock provider."
assert_stderr_contains "no turn 5"
assert_stderr_contains "not both"
mock_stop 1
pass
