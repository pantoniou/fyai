#!/bin/bash
# SPDX-License-Identifier: MIT
# Two clients of one session, one on a light terminal and one on a dark one,
# each show the running sub-agent with their own colours at the same time: the
# card of its task is the card of the prompt on each screen. The watcher
# attaches while the sub-agent runs.
set -eu
. "$(dirname "$0")/../remote-harness.sh"

remote_test_setup agent_two_themes.json
"$FYAI_BIN" --set tools=true --set api=responses --set builtin_shell=true \
	--set "api_url=$MOCK_URL/v1/responses" >/dev/null 2>&1
mock_watch
export COLORTERM=truecolor

# The driver is light. It waits for the end, which the watcher releases.
pty_run "$TEST_DIR/driver.out" \
    "$FYAI_BIN" --theme ember:auto -b two/themes remote connect <<PTY &
background: rgb:ffff/ffff/ffff
timeout: 60
steps:
  - wait-screen: "❯"
  - type: delegate a greeting to a sub-agent
  - wait-screen: print a greeting with the shell
    timeout: session
  - checkpoint: $TEST_DIR/light.txt
  - wait-screen: Delegated and done.
    timeout: session
PTY
DRIVER_PID=$!
# The parent, then the two requests of the sub-agent: it is at work.
wait_requests 3

pty_run "$TEST_DIR/watcher.out" \
    "$FYAI_BIN" --theme ember:auto -b two/themes remote connect --watch <<PTY ||
background: rgb:1e1e/1e1e/2e2e
ready: two/themes
timeout: 60
steps:
  - wait-screen: print a greeting with the shell
    timeout: session
  - checkpoint: $TEST_DIR/dark.txt
  - touch: $TEST_DIR/release
  - wait-screen: Delegated and done.
    timeout: session
  - write: "\x03"
PTY
	fail "the watcher did not show the sub-agent: $(tail -c 2000 "$TEST_DIR/watcher.out")"
wait "$DRIVER_PID" ||
	fail "the driver did not run: $(tail -c 2000 "$TEST_DIR/driver.out")"

"$PYTHON" -I - "$TEST_DIR/light.txt" "$TEST_DIR/dark.txt" <<'PY' ||
import sys

def card(path, text):
    rows, styles = [], {}
    for line in open(path):
        line = line.rstrip("\n")
        if line.startswith("R|"):
            rows.append(line[2:])
        elif line.startswith("S|"):
            _, row, runs = line.split("|", 2)
            styles[int(row)] = runs.split()
    for i, row in enumerate(rows):
        col = row.find(text)
        if col < 0:
            continue
        runs = styles.get(i, [])
        for span, style in zip(runs[0::2], runs[1::2]):
            start, end = (int(x) for x in span.split("-"))
            if start <= col <= end:
                return style.split("/")[1]
    sys.exit("not on the screen of %s: %s" % (path, text))

for path, light in ((sys.argv[1], True), (sys.argv[2], False)):
    ground = card(path, "print a greeting with the shell")
    if not ground.startswith("#"):
        sys.exit("the task has no card: " + ground)
    r, g, b = (int(ground[k:k + 2], 16) for k in (1, 3, 5))
    if (299 * r + 587 * g + 114 * b >= 128000) != light:
        sys.exit("%s: the card of the task is %s" % (path, ground))
    prompt = card(path, "delegate a greeting")
    if ground != prompt:
        sys.exit("%s: the card of the task is %s, that of the prompt %s"
                 % (path, ground, prompt))
PY
	fail "a client does not show the sub-agent with its own theme"

remote_test_stop
mock_stop 4
pass
