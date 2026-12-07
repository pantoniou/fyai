#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a tool call is recorded in the transcript once it and every
# preceding call have ended, even while later calls still run. The read
# finishes first and appears while the shell call waits on a FIFO; the shell
# ends only after the test writes to the FIFO.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
i=1
while [ "$i" -le 200 ]; do
	echo "line $i"
	i=$((i + 1))
done >big.txt
export TMPDIR
mkfifo "$TMPDIR/order-release"
mock_start ui_tool_order_early.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set builtin_shell=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
cols: 100
steps:
  - type: read and run
  - wait-screen: "lines 41–80 of 200"
    timeout: session
  - touch: "${TMPDIR}/order-release"
  - wait-screen: "Both done."
    timeout: session
PTY

"$PYTHON" - "$TEST_DIR/pty.out" <<'PY' || fail "the read was not shown before the shell ended"
import sys

data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
read = data.find("lines 41–80 of 200")
shell = data.find("shell-released")
if read < 0 or shell < 0:
    raise SystemExit("missing output: read=%d shell=%d" % (read, shell))
if read > shell:
    raise SystemExit("the read head came after the shell output")
PY

mock_stop 2
pass
