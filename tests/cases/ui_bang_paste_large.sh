#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a paste larger than the queue of a terminal reaches the program
# of a tile whole. The program does not read while the paste arrives: it waits
# on a FIFO, which the driver opens after the paste. The terminal takes some
# kilobytes, and the session keeps the rest until the program reads it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
GATE="$TEST_DIR/gate"
mkfifo "$GATE"
PASTE=$(printf '%*s' 100000 '' | tr ' ' x)

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -k test-key -m mock-model -i <<PTY
timeout: 40
steps:
  - type: "!stty raw -echo; echo ready-to-paste; read _ <'$GATE'; awk 'BEGIN { RS = \"Z\" } { print \"got\", gsub(/x/, \"\"); exit }'"
  - wait-screen: ready-to-paste
    timeout: session
  - write: "\e[200~${PASTE}Z\e[201~"
  - touch: "$GATE"
    timeout: session
  - wait-screen: "got "
    timeout: session
  # Keys go to the program until fyai sees that it ended.
  - wait-screen: "Esc closes"
    timeout: session
  - write: "\\e"
  - type: /exit
PTY

cast_grep "got 100000" ||
	fail "the program did not get the whole paste: $(grep -ao 'got [0-9]*' "$TEST_DIR/pty.out" | tail -1)"
pass
