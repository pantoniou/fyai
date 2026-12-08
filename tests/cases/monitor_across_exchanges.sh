#!/bin/bash
# SPDX-License-Identifier: MIT
# A monitor lives past the exchange that started it: its command still runs
# during the next one, and ends with the session.
set -eu
. "$(dirname "$0")/../harness.sh"
command -v flock >/dev/null || exit 77

fyai_test_setup
mock_start monitor_across_exchanges.json

pty_run "$TEST_DIR/pty.out" \
	"$FYAI_BIN" -k test-key --set display/stream=false --set tools=true \
	--set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
steps:
  - type: arm
  - wait: armed.
    timeout: session
  - wait-file: "${TEST_DIR}/monitor.ready"
    equals: ready
    timeout: session
  - type: check
  - wait: checked.
    timeout: session
PTY

assert_request 3 \
	'any("LOCK-HELD" in m.get("content", "") for m in r["body"]["messages"] '\
'if m.get("role") == "tool")'
flock -w 20 monitor.lock true || fail "the monitor outlived the session"
mock_stop 4
pass
