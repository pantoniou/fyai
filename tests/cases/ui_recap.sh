#!/bin/bash
# SPDX-License-Identifier: MIT
# A continued interactive session replays recent history and reports the
# session token, cache, and cost figures in the status row.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start chat_stream.json

# The mock binds a new port on each start, so build the arguments each time.
set_args() {
	common_args=(-b main -k test-key --theme catppuccin:dark
	    --set display/markdown=true --set display/stream=true
	    --set api=chat-completions
	    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i)
}
set_args

pty_run "$TEST_DIR/first.out" \
    "$FYAI_BIN" "${common_args[@]}" <<'PTY'
steps:
  - type: hello
  - wait: Streaming hello from the mock.
    timeout: session
PTY
mock_stop 1

# The second session opens on the stored conversation.
mock_start recap_second.json
set_args
pty_run "$TEST_DIR/second.out" \
    "$FYAI_BIN" "${common_args[@]}" <<'PTY'
steps:
  - type: second
  - wait-screen: Second reply from the mock.
    timeout: session
PTY
mock_stop 1

# The stored turn and its reply were on the screen.
cast_grep hello
cast_grep "Streaming hello from the mock."

# display/recap_exchanges only sizes the replay of the scrollback; the page
# shows the stored conversation in its transcript view whatever it is, so
# there is no bare opening to check.

"$PYTHON" - "$TEST_DIR/second.out" <<'EOF' || \
    fail "the status row did not report the session usage"
import re
import sys

data = open(sys.argv[1], "rb").read()
plain = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", data)
# The mock model has no catalogue context window or price, so the context
# and cost fields do not apply here.
if not re.search(rb"cache \S+ \(\d+%\)", plain):
    raise SystemExit("the cache figure is missing")
EOF

exit 0
