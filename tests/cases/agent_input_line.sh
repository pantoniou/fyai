#!/bin/bash
# SPDX-License-Identifier: MIT
# agent_input gives a running sub-agent a line: it enters the conversation of
# the sub-agent as a message of the user.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_input_line.json
run_fyai --set display/stream=false --set api=responses --set tools=true \
	--set api_url="$MOCK_URL/v1/responses" -m mock-model \
	"start the agent input test"
assert_status 0
assert_stdout_contains "The line was delivered."
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the sub-agent did not get the line"
import json, sys
for l in open(sys.argv[1]):
    items = json.loads(l)["body"]["input"]
    if items[-1].get("role") == "user" and items[-1].get("content") == "typed-by-parent":
        assert any("Wait for a line." == i.get("content") for i in items), items
        break
else:
    sys.exit("no request ends with the line")
PY
mock_stop 7
pass
