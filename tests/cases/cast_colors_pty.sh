#!/bin/bash
# SPDX-License-Identifier: MIT
# The recording names the background of the terminal in its header, so that a
# renderer draws the cells that have no colour of their own as the terminal did.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark --cast "$TEST_DIR/run.cast" -i <<'PTY'
rows: 30
cols: 100
background: rgb:1e1e/2020/2828
timeout: 30
wait_timeout: 15
steps:
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/run.cast" <<'PYEOF' || fail "the header lacks the background"
import json, sys
head = json.loads(open(sys.argv[1]).readline())
got = head.get("fyai", {}).get("background")
if got != "#1e2028":
    raise SystemExit("background is %r" % got)
PYEOF

pass
