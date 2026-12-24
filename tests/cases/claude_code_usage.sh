#!/bin/bash
# SPDX-License-Identifier: MIT
# /usage of the claude-code backend asks the CLI for the meters of its login.
# It sends no user message, and reset times are in the local time zone.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
fake_claude_install claude_code_backend.json
"$FYAI_BIN" --set api=claude-code \
	--set "claude_code/command=$FAKE_CLAUDE" >/dev/null 2>&1 ||
	fail "configure the project"

export TZ=UTC-2
run_fyai auth claude-code usage
assert_status 0
assert_stdout_contains "| 5h "
assert_stdout_contains "| wk "
assert_stdout_contains "01 Jan 18:00"

"$PYTHON" - "$FAKE_CLAUDE_LOG" <<'PYEOF' || fail "the CLI log"
import json, sys
log = [json.loads(l) for l in open(sys.argv[1])]
assert not [e for e in log if e["event"] == "user"], log
argv = [e for e in log if e["event"] == "start"][0]["argv"]
assert "--mcp-config" not in argv, argv
PYEOF

# The footer of a session on the subscription shows its limits unasked.
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --color off --set display/markdown=true -i <<'PTY'
rows: 30
cols: 140
steps:
  - wait-screen: "team 5h 30% wk 63%"
    timeout: session
  - type: "/exit"
PTY
pass
