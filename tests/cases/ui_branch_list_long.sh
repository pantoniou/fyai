#!/bin/bash
# SPDX-License-Identifier: MIT
# A branch view is a record: with display/command_output set to transcript it
# reaches the transcript whole, every row of it, and draws no pane chrome. The
# recording says what the screen showed.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

for i in $(seq -w 1 20); do
	run_fyai branch create "row$i"
	assert_status 0
done
run_fyai checkout main
assert_status 0

pty_run "$TEST_DIR/branch-list.out" \
    "$FYAI_BIN" -k test-key --theme catppuccin:dark \
    --set display/markdown=true --set display/command_output=transcript \
    -m mock-model -i <<'PTY'
steps:
  - type: "/branch --all"
  - wait-screen: row20
    timeout: session
PTY

# The view draws no pane heading, and every branch reaches the screen.
cast_grep_not "● branch"
for i in $(seq -w 1 20); do
	cast_grep "row$i"
done

pass
