#!/bin/bash
# SPDX-License-Identifier: MIT
# A sub-agent draws its task on the card that the prompt of the user has: light
# on a light terminal, and mixed with the background of that terminal. The
# client renders the model of the sub-agent, at the start and after the
# terminal changes its scheme.
set -eu
. "$(dirname "$0")/../harness.sh"

# session LABEL BACKGROUND [STEP]: the screen while the sub-agent works.
session()
{
	fyai_test_setup
	mock_start agent_tool_responses.json
	COLORTERM=truecolor \
	pty_run "$TEST_DIR/pty.out" \
	    "$FYAI_BIN" -k test-key --theme ember:auto \
	    --set display/markdown=true --set display/stream=false \
	    --set tools=true --set api=responses --set builtin_shell=true \
	    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<PTY ||
background: $2
scheme_reports: true
steps:
  - wait-screen: "❯"
  - wait-raw: "?2031h"
${3:-}
  - type: delegate a greeting to a sub-agent
  - wait-screen: print a greeting with the shell
    timeout: session
  - checkpoint: $TEST_DIR/screen.txt
  - wait-screen: Delegated and done.
    timeout: session
PTY
		fail "$1: the session did not run: $(tail -c 2000 "$TEST_DIR/pty.out")"
	mock_stop 4
	"$PYTHON" -I - "$TEST_DIR/screen.txt" "$1" <<'PY' ||
import sys

rows, styles = [], {}
for line in open(sys.argv[1]):
    line = line.rstrip("\n")
    if line.startswith("R|"):
        rows.append(line[2:])
    elif line.startswith("S|"):
        _, row, runs = line.split("|", 2)
        styles[int(row)] = runs.split()
want_light = sys.argv[2].endswith("light")

def card(text):
    for i, row in enumerate(rows):
        col = row.find(text)
        if col < 0:
            continue
        runs = styles.get(i, [])
        for span, style in zip(runs[0::2], runs[1::2]):
            start, end = (int(x) for x in span.split("-"))
            if start <= col <= end:
                return style.split("/")[1]
    sys.exit("not on the screen: " + text)

ground = card("print a greeting with the shell")
if not ground.startswith("#"):
    sys.exit("the task has no card: " + ground)
r, g, b = (int(ground[k:k + 2], 16) for k in (1, 3, 5))
if (299 * r + 587 * g + 114 * b >= 128000) != want_light:
    sys.exit("the card of the task is " + ground)
prompt = card("delegate a greeting")
if ground != prompt:
    sys.exit("the card of the task is %s, that of the prompt %s"
             % (ground, prompt))
PY
		fail "$1: the sub-agent does not draw for the terminal"
}

session light rgb:ffff/ffff/ffff
session dark rgb:1e1e/1e1e/2e2e
session dark-to-light rgb:1e1e/1e1e/2e2e '  - write: "\x1b[?997;2n"
  - frame: 1'

pass
