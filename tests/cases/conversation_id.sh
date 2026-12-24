#!/bin/bash
# SPDX-License-Identifier: MIT
# Conversation identity follows a branch, not its name or exported history.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

read_id() {
	run_fyai branch show "$1" --output json
	assert_status 0
	ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json
import re
import sys

with open(sys.argv[1]) as f:
    value = json.load(f)["conversation_id"]
assert re.fullmatch(r"[0-9a-f]{32}", value), value
print(value)
PY
	) || fail "invalid conversation ID for $1"
}

read_id main
original=$ID
run_fyai branch describe main "same conversation"
assert_status 0
read_id main
[ "$ID" = "$original" ] || fail "branch update changed the ID"

run_fyai branch create fork main
assert_status 0
read_id fork
[ "$ID" != "$original" ] || fail "fork copied the parent ID"
fork_id=$ID

run_fyai checkout fork
assert_status 0
run_fyai branch rename fork renamed
assert_status 0
read_id renamed
[ "$ID" = "$fork_id" ] || fail "rename changed the ID"

run_fyai reset main
assert_status 0
read_id renamed
[ "$ID" != "$fork_id" ] || fail "reset kept the old ID"
before_clear=$ID

run_fyai clear
assert_status 0
read_id renamed
[ "$ID" != "$before_clear" ] || fail "clear kept the old ID"
before_import=$ID

run_fyai export -o saved.md main
assert_status 0
if grep -q 'conversation_id' saved.md; then
	fail "portable export included the conversation ID"
fi
run_fyai import -i saved.md
assert_status 0
read_id renamed
[ "$ID" != "$before_import" ] || fail "import kept the old ID"
[ "$ID" != "$original" ] || fail "import copied the source ID"
read_id main
[ "$ID" = "$original" ] || fail "other branch operations changed the ID"
