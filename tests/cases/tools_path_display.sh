#!/bin/bash
# SPDX-License-Identifier: MIT
# A tool call shows a path under the project relative to it and a path under
# the home directory under ~. The call itself keeps the absolute path.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mkdir proj
cd proj
printf 'sandbox_profile: none\ndisplay:\n  markdown: false\nview:\n  track_project: false\n  tool_diff: false\n' > config.yaml
run_fyai init
assert_status 0
rm -f config.yaml
proj="$TEST_DIR/proj"
mkdir sub
echo 'inside' > sub/a.txt

"$PYTHON" - "$TEST_DIR/scenario.json" "$proj" "$HOME" <<'PY'
import json, sys
out, proj, home = sys.argv[1:]
def call(n, name, args):
    return {"id": f"call_{n}", "type": "function",
            "function": {"name": name, "arguments": json.dumps(args)}}
def step(message, reason):
    return {"response": {"id": "c", "object": "chat.completion", "created": 1,
        "model": "mock-model",
        "choices": [{"index": 0, "message": message, "finish_reason": reason}],
        "usage": {"prompt_tokens": 1, "completion_tokens": 1, "total_tokens": 2}}}
calls = [
    call(1, "read_file", {"path": proj + "/sub/a.txt"}),
    call(2, "read_file", {"path": home + "/notes.txt"}),
    call(3, "read_file", {"path": proj + "-other/b.txt"}),
    call(4, "write_file", {"path": proj + "/sub/w.txt", "content": "x"}),
    call(5, "apply_patch", {"patch": "*** Begin Patch\n*** Add File: " + proj +
                            "/sub/p.txt\n+y\n*** End Patch\n"}),
]
json.dump({"steps": [
    step({"role": "assistant", "content": None, "tool_calls": calls}, "tool_calls"),
    step({"role": "assistant", "content": "done"}, "stop"),
]}, open(out, "w"))
PY
mock_start "$TEST_DIR/scenario.json"

run_fyai --set api=chat-completions --set display/stream=false --set tools=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "go"
assert_status 0

# The display is shortened; the call that goes back to the model is not.
assert_request 1 "any('$proj/sub/a.txt' in c['function']['arguments'] for m in r['body']['messages'] for c in (m.get('tool_calls') or []))"
assert_request 1 'any(m.get("role") == "tool" and "inside" in m.get("content", "") for m in r["body"]["messages"])'
mock_stop 2

run_fyai history --raw
assert_status 0
assert_stdout_contains '**read** `sub/a.txt`'
assert_stdout_contains '**read** `~/notes.txt`'
assert_stdout_contains "**read** \`$proj-other/b.txt\`"
assert_stdout_contains '**write** `sub/w.txt`'
assert_stdout_contains '**add** `sub/p.txt`'
pass
