#!/bin/bash
# SPDX-License-Identifier: MIT
# `session call` without a terminal draws the call in full, then the diff of
# its exchange. It prints no help line and cuts no row at the terminal width.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

IGNORE='view/ignore=["port","served","mock.log","requests.jsonl","stdout","stderr","out","err","tmp","config.yaml"]'

printf 'alpha line\nkeep\n' > existing.txt
printf 'ignored.log\n' > .gitignore
mock_start tool_diff.json
run_fyai --set api=chat-completions --set display/stream=false --set tools=true \
	 --set "$IGNORE" --set view/tool_diff=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "edit the files"
assert_status 0
assert_stdout_contains 'All done.'

run_fyai --set "$IGNORE" session call edit
assert_status 0
assert_stdout_contains 'diff --git a/made.txt b/made.txt'
assert_stdout_contains '+beta line'
assert_stdout_not_contains 'press a key'
# No row is cut at the width of the terminal.
assert_stdout_contains "sed -i 's/alpha/beta/' existing.txt && echo ran"

# --no-title leaves out the title row that a pane shows itself.
run_fyai --set "$IGNORE" session call edit --no-title
assert_status 0
assert_stdout_not_contains 'shell'
assert_stdout_contains "echo ran"

# Two groups in one exchange: the pane of a call shows the diff of its own group.
mock_start session_call_groups.json
run_fyai --new --set api=chat-completions --set display/stream=false --set tools=true \
	 --set view/tool_diff=true --set "$IGNORE" \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "write two files"
assert_status 0
run_fyai --set "$IGNORE" session call first
assert_status 0
assert_stdout_contains 'first.txt'
assert_stdout_not_contains 'second.txt'
run_fyai --set "$IGNORE" session call second
assert_status 0
assert_stdout_contains 'second.txt'
assert_stdout_not_contains 'first.txt'
echo ok
