#!/bin/bash
# SPDX-License-Identifier: MIT
# `session call` shows the group of a call: every call of the response that
# made it, with its output. Calls that run together cannot be told apart, so a
# pane for one of them shows all of them.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start tools_parallel.json
run_fyai --set api=chat-completions --set display/stream=false --set tools=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model \
	 "run both independent commands"
assert_status 0
mock_stop 2

run_fyai session call call_wait
assert_status 0
assert_stdout_contains 'first-ok'
assert_stdout_contains 'second-ok'

run_fyai session call call_mark
assert_status 0
assert_stdout_contains 'first-ok'
assert_stdout_contains 'second-ok'
echo ok
