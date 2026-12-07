#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that history renders indented diff rows inside the terminal width.
# Rendering must reserve columns for the post-render indent so a long added
# line does not reach column 40 in a 40-column terminal.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

IGNORE='view/ignore=["port","served","mock.log","requests.jsonl","stdout","stderr","out","err","tmp","config.yaml"]'

printf 'alpha line\nkeep\n' > existing.txt
mock_start tool_diff_wide.json
run_fyai --set api=chat-completions --set display/stream=false --set tools=true \
	 --set "$IGNORE" --set view/tool_diff=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "edit the files"
assert_status 0
COLUMNS=40 run_fyai --set display/markdown=true history
assert_status 0
assert_stdout_contains 'hello with a'

# Diff rows stay under 40 columns, leaving the last column free.
"$PYTHON" - "$TEST_DIR/stdout" <<'PYEOF' ||
import sys
rows = [r.rstrip("\n") for r in open(sys.argv[1], encoding="utf-8")
        if "│ +hello with a" in r]
assert rows and all(len(r) < 40 for r in rows), rows
PYEOF
	fail 'a row of the diff reaches the edge of 40 columns'
pass
