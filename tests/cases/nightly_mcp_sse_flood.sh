#!/bin/bash
# SPDX-License-Identifier: MIT
# Nightly: a long server-sent-event answer must not grow the memory of fyai.
# A server answers one call with about 150 MB of progress notifications. The
# peak resident size of fyai stays under a bound that is far below the size
# of the stream; the progress messages are not kept. Before the fix, the peak
# followed the size of the stream.
set -eu
. "$(dirname "$0")/../harness.sh"

# An ASAN build keeps a quarantine and shadow memory, so its peak is no gauge.
[ "${FYAI_ASAN:-0}" = "1" ] && skip "the peak size of an ASAN build is no gauge"

LIMIT_KB=${FLOOD_LIMIT_KB:-100000}

fyai_test_setup
mock_start mcp_events.json
mkfifo "$TEST_DIR/mcp-port"
MCP_HTTP_PORT="$TEST_DIR/mcp-port" "$PYTHON" "$TESTS_DIR/mock/mock_mcp_sse_flood.py" 2>"$TEST_DIR/flood.err" &
server=$!
fyai_test_on_exit "kill $server 2>/dev/null || true"
read -r port <"$TEST_DIR/mcp-port"
rm -f "$TEST_DIR/mcp-port"

# Keep the highest peak that the client shows while the call runs.
peak="$TEST_DIR/peak"
echo 0 >"$peak"
(
	while :; do
		pid=$(pgrep -n -f "mcp/servers/src=.*127.0.0.1:$port" || true)
		if [ -n "$pid" ]; then
			# Without /proc, sample the present size: the growth
			# that this case finds stays until the call ends.
			if [ -r "/proc/$pid/status" ]; then
				kb=$(awk '/^VmHWM:/ {print $2}' "/proc/$pid/status" 2>/dev/null || true)
			else
				kb=$(ps -o rss= -p "$pid" 2>/dev/null | tr -d ' ' || true)
			fi
			[ -n "$kb" ] && [ "$kb" -gt "$(cat "$peak")" ] && echo "$kb" >"$peak"
		fi
		sleep 0.2
	done
) &
mon=$!
fyai_test_on_exit "kill $mon 2>/dev/null || true"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true \
    --set "mcp/servers/src={endpoint: 'http://127.0.0.1:$port/mcp'}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 150
steps:
  - type: use src flood
  - wait: flood over
    timeout: 120
  - type: /exit
PTY
mock_stop

max=$(cat "$peak")
[ "$max" -gt 0 ] || fail "the peak size of fyai was never read"
[ "$max" -lt "$LIMIT_KB" ] ||
	fail "fyai grew to $max kB on a 150 MB stream (limit $LIMIT_KB kB)"
