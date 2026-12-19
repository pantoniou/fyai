#!/bin/bash
# SPDX-License-Identifier: MIT
# A double click in the fullscreen transcript. On the header row of a fenced
# block it copies the block without its rules and margin. On the title row of
# a tool call it opens `fyai -b BRANCH session call CALL` in a tile (here
# display/terminal_host is tiles), which shows the output that the transcript
# cuts. The tile takes the whole pane, and `y` in it copies the call through the
# terminal clipboard. The wheel over the tile reaches the pager as a mouse report, and a drag over
# its screen copies the cells it covers.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ui_double_click.json
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen --set display/work_controls=full \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
rows: 24
cols: 100
steps:
  - type: run it
  - wait-screen: the end
    timeout: session
  - double-click: python
  - wait-copy: fence-body-one
  - double-click: shell
  - wait-screen: row-14
    timeout: session
  - drag: row-12
  - wait-copy: row-12
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - write: "\x1b[<65;10;10M"
  - wait-screen: row-30
    timeout: session
  - write: y
  - wait-copy: row-21
  - write: q
  - wait-gone: row-30
    timeout: session
  - wait-screen: the end
    timeout: session
  - type: /exit
PTY
mock_stop 2
echo ok
