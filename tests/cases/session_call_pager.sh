#!/bin/bash
# SPDX-License-Identifier: MIT
# `session call` on a terminal runs a pager on the alternate screen. It cuts no
# row at the width: a terminal narrower than a row shows a window of it, and
# `l` scrolls the window right. `q` closes the pager.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

mock_start tool_diff.json
run_fyai --set api=chat-completions --set display/stream=false --set tools=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "edit the files"
assert_status 0
mock_stop 2

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -k test-key --theme dark session call edit <<'PTY'
rows: 30
cols: 50
ready: shell
steps:
  - write: "\x1b[<65;5;5M"
  - write: "\x1b"
  - write: "[<64;5;5M"
  - type: llll
  - wait-raw: No such file or directory
    timeout: session
  - type: q
PTY

# A lone escape closes it.
pty_run "$TEST_DIR/pty2.out" "$FYAI_BIN" -k test-key --theme dark session call edit <<'PTY'
rows: 30
cols: 50
ready: shell
steps:
  - write: "\x1b"
  - wait-raw: "?1049l"
    timeout: session
PTY
echo ok
