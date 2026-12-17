#!/bin/bash
# SPDX-License-Identifier: MIT
# /session sandbox profile lockdown starts the worker again. The client sends the output of
# the command to the worker as a record, and the new worker can read it
# before its stream starts. It drops the record and refuses nothing, and the
# next prompt gets its answer.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_mermaid_block.json
driver=0
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set display/command_output=transcript --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY' ||
timeout: 30
wait_timeout: 15
steps:
  - type: /session sandbox profile lockdown
  - wait-screen: the session restarted
  - wait-screen: "❯"
  - type: draw the flow
  - wait-screen: peek
    timeout: session
PTY
    driver=$?
# A host can refuse the restart, or the view that the profile asks for.
if [ "$driver" -ne 0 ] &&
   grep -a -q -e "sandbox profile: " -e "credential isolation is not available" \
	"$TEST_DIR/pty.out" &&
   ! grep -a -q "the session restarted" "$TEST_DIR/pty.out"; then
	skip "/session sandbox profile lockdown does not start the worker again on this host"
fi
[ "$driver" -eq 0 ] ||
    fail "no answer after the restart: $(tail -c 2000 "$TEST_DIR/pty.out")"
if grep -a -q "refused" "$TEST_DIR/pty.out"; then
    fail "the worker refused a request: $(grep -a -o 'refused[^|]*' "$TEST_DIR/pty.out" | head -1)"
fi
mock_stop 1

pass
