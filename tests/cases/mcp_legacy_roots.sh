#!/bin/bash
# SPDX-License-Identifier: MIT
# A legacy stdio server asks for the roots of the client, and gets the working
# directory, or the paths of the "roots" key. The client declares the roots
# capability in initialize.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

mkdir -p "$TEST_DIR/extra"
log="$TEST_DIR/stdio-roots.jsonl"

run_roots() {
	local roots="$1"

	rm -f "$log"
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ROOTS_PROBE: '1'}$roots}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	assert_stdout_contains "Stdio MCP completed."
	mock_stop 2
}

check() {
	"$PYTHON" - "$log" "$1" <<'PY'
import json, os, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
init = [r["request"] for r in rows if r.get("request", {}).get("method") == "initialize"][0]
assert init["params"]["capabilities"].get("roots") == {}, init
answer = [r["roots_answer"] for r in rows if "roots_answer" in r][0]
roots = answer["result"]["roots"]
assert len(roots) == 1 and roots[0]["uri"].startswith("file://"), roots
assert roots[0]["uri"] == "file://" + os.path.realpath(sys.argv[2]), (roots, sys.argv[2])
assert roots[0]["name"] == os.path.basename(os.path.realpath(sys.argv[2])), roots
PY
}

run_roots ""
check "$PWD"
run_roots ", roots: ['$TEST_DIR/extra']"
check "$TEST_DIR/extra"
pass
