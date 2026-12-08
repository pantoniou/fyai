#!/bin/bash
# SPDX-License-Identifier: MIT
# The short result under the input goes when the user submits a line, also
# when no frame shows the line in the input first.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_basic.json

pty_run "$TEST_DIR/pty.out" \
	"$FYAI_BIN" -k test-key --set display/stream=false \
	--set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
steps:
  - type: /kill nobody
  - wait-screen: is called 'nobody'
  - type: question
  - wait-screen: Hello from
  - wait-gone: is called 'nobody'
PTY
mock_stop 1
pass
