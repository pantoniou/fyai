#!/bin/bash
# SPDX-License-Identifier: MIT
# `/mcp tools` lists the tools of the servers with the title of each and its
# hints: `!` for a destructive tool, `open` for one that reaches outside.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_stdio.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true \
    --set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/stdio.jsonl', MCP_HINTS: '1'}}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: /mcp tools
  - wait: Echo Tool
    timeout: session
  - type: /exit
PTY
grep -a -q 'echo.*Echo Tool.*! open.*Echo over stdio' "$TEST_DIR/pty.out" ||
	fail "the tool row has no title and hints"
pass
