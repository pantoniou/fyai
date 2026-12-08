#!/bin/bash
# SPDX-License-Identifier: MIT
# /kill NAME stops a monitor, and /kill --all stops the monitors, the
# background commands and the shell sessions that are left. The model is
# told of each monitor that the user stopped.
set -eu
. "$(dirname "$0")/../harness.sh"
command -v flock >/dev/null || exit 77

fyai_test_setup
mock_start kill_all.json

pty_run "$TEST_DIR/pty.out" \
	"$FYAI_BIN" -k test-key --set display/stream=false --set tools=true \
	--set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
rows: 70
steps:
  - type: arm
  - wait: armed.
    timeout: session
  - wait-file: "${TEST_DIR}/one.ready"
    equals: ready
    timeout: session
  - wait-file: "${TEST_DIR}/mon.ready"
    equals: ready
    timeout: session
  - wait-file: "${TEST_DIR}/bg.ready"
    equals: ready
    timeout: session
  - wait-file: "${TEST_DIR}/ses.ready"
    equals: ready
    timeout: session
  - type: /kill one
  - wait: noted.
    timeout: session
  - type: /kill --all
  - wait: checked.
    timeout: session
  - type: /kill --all
  - wait: nothing to stop
    timeout: session
PTY

cast_grep 'stopping monitor one'
cast_grep 'stopping monitor mon'
cast_grep 'stopping monitor bg'
cast_grep 'stopping shell ses'
assert_request 2 \
	'"[monitor '\''one'\'' stopped by the user]" in json.dumps(r["body"])'
assert_request 4 \
	'"[monitor '\''mon'\'' stopped by the user]" in json.dumps(r["body"]) '\
'and "[shell '\''bg'\'' ended: stopped by the user]" in json.dumps(r["body"])'
for n in one mon bg ses; do
	assert_request 4 "\"$n-FREE\" in json.dumps(r[\"body\"])"
done
mock_stop 5
pass
