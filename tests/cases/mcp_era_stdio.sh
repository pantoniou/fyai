#!/bin/bash
# SPDX-License-Identifier: MIT
# The protocol era of a stdio MCP server, found by the probe (protocol: auto):
# a modern server gets server/discover and requests with their version in
# _meta, and no initialize; a legacy server answers the probe with an error,
# and a silent one with nothing until probe_timeout, and both are initialized.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# run ERA [EXTRA...]: one session against the mock in ERA; its log in
# $TEST_DIR/stdio-ERA.jsonl.
run_era() {
	local era="$1"
	local log="$TEST_DIR/stdio-$era.jsonl"

	shift
	mock_start mcp_stdio.json
	run_fyai --set api=chat-completions --set display/stream=false \
		--set mcp/enabled=true --set mcp/protocol=auto "$@" \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$log', MCP_ERA: '$era'}}" \
		--set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "use local echo"
	assert_status 0
	assert_stdout_contains "Stdio MCP completed."
	mock_stop 2
}

check() {
	"$PYTHON" - "$@" <<'PY'
import json, sys
era, expect = sys.argv[1], sys.argv[2].split(",")
rows = [json.loads(l) for l in open("%s/stdio-%s.jsonl" % (sys.argv[3], era))]
reqs = [r["request"] for r in rows[:-1]
        if r["request"]["method"] != "notifications/cancelled"]
assert [r["method"] for r in reqs] == expect, [r["method"] for r in reqs]
meta = "io.modelcontextprotocol/protocolVersion"
for r in reqs:
    has = meta in r.get("params", {}).get("_meta", {})
    if era == "modern" and r["method"] != "notifications/initialized":
        assert has, r
        assert r["params"]["_meta"][meta] == "2026-07-28", r
    elif r["method"] != "server/discover":
        assert not has, r
PY
}

LEGACY=server/discover,initialize,notifications/initialized,tools/list,tools/call
run_era modern
check modern server/discover,tools/list,tools/call "$TEST_DIR"
run_era legacy
check legacy $LEGACY "$TEST_DIR"
run_era silent --set mcp/probe_timeout=1
check silent $LEGACY "$TEST_DIR"
pass
