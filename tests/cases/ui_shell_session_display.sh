#!/bin/bash
# SPDX-License-Identifier: MIT
# The display of a terminal session belongs to the session, not to the calls
# that drive it.
#
# The watch for a program stopped for input is off here. This case leaves a
# shell at its prompt, which that watch reports as a turn of its own, and the
# scenario has no answer for it: what a session displays is the subject, and
# `case_shell_input_wanted` is where that watch is covered.
#
# The call that opens one shows a screen marked running for as long as the
# program is there, and that screen is committed when it goes. The calls that
# type into it and read it show nothing of their own: what they did is on that
# screen. They are still recorded as they always were, which the tool messages
# of the request show.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start shell_session_held.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true --set api=chat-completions \
    --set shell/input_poll_ms=0 \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
rows: 60
snapshot: "${TEST_DIR}/snapshot.out"
steps:
  - type: drive the shell
  # The mock holds the read of the screen until the live tile shows the echo.
  - wait-screen: "echo FROM-SESSION"
    timeout: session
  - touch: "${TEST_DIR}/read-screen"
  - wait-screen: done.
    timeout: session
  - wait-screen: "   shell [lines]"
  - wait-screen: "● shell [lines]"
  - type: "/status"
  - wait-screen: "● status"
  - frame: 2
PTY

"$PYTHON" - "$TEST_DIR/pty.out" <<'EOF' || fail "the session display is wrong"
import re
import sys

data = open(sys.argv[1], "rb").read()
plain = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", data)
plain = re.sub(rb"\x1b\][^\x07\x1b]*(\x07|\x1b\\\\)", b"", plain)

# The calls that drive the session are not shown at all.
for name in (b"shell_input", b"shell_output", b"shell_close"):
    if name in plain:
        raise SystemExit("%s was displayed" % name.decode())
# Nor is the text of their results, which is what a tool body would carry.
if b"the lines since the last read" in plain:
    raise SystemExit("a session reading was displayed as a tool result")

# Require program output below the session title and gutter.
if b"FROM-SESSION" not in plain:
    raise SystemExit("the screen of the session was never shown")
import os

sys.path.insert(0, os.environ["TESTS_DIR"])
from tile_assert import frames

for disp in frames(data, 60, 100):
    for row in disp:
        if re.search("\u2502 .*FROM-SESSION", row):
            raise SystemExit("the screen of the session drew a margin rule")

# Require line feeds to return each screen row to its tile margin.
# Locate each screen from its nearest left separator and gutter.
import os

sys.path.insert(0, os.environ["TESTS_DIR"])
from tile_assert import frames

seen = 0
for disp in frames(data, 60, 100):
    for row in disp:
        at = row.find("PIPE-")
        if at < 0:
            continue
        bar = row.rfind("\u2503", 0, at)
        # Skip the separator and gutter before reading a tile.
        left = (0 if bar < 0 else bar + 2) + 2
        seen += 1
        if row[left:at].strip() != "":
            continue        # Earlier tile content precedes this text.
        if row[left:at] != "":
            raise SystemExit("a line feed did not return the carriage: %r"
                             % row)
if not seen:
    raise SystemExit("the screen of the second session was never shown")

# Require the command between the call title and program screen.
head = False
for disp in frames(data, 60, 100):
    for i, row in enumerate(disp):
        # First program-screen row.
        if i < 2 or "echo FROM-SESSION" not in row:
            continue
        if ("sh -i" in disp[i - 1] and
                "shell [box] a shell" in disp[i - 2]):
            head = True
if not head:
    raise SystemExit("the terminal session did not show its command "
                     "between its title and its screen")

# While the program is there the session is marked running (yellow), and the
# screen that is committed when it goes is marked done (green).
if not re.search(rb"\x1b\[33m(?:\x1b\[[0-9;]*m)*\xe2\x97\x8f[^\n]*shell", data):
    raise SystemExit("the session was never marked running")
if not re.search(rb"\x1b\[32m(?:\x1b\[[0-9;]*m)*\xe2\x97\x8f[^\n]*shell", data):
    raise SystemExit("the session was never committed as done")

# The blink is host-side: the driver waited for the screen to show the mark
# off and then on again on the live session row, before it sent /status.
EOF

# The screen once /status showed: no completed session stands below it.
cast_screen --at "step 9" --text > "$TEST_DIR/status.txt"
"$PYTHON" - "$TEST_DIR/status.txt" <<'EOF' || fail "completed shell session remained in the work pane"
import sys

lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
status = [i for i, line in enumerate(lines) if "\u25cf status" in line]
if not status:
    raise SystemExit("the post-completion status pane was not shown")
stale = [line for line in lines[status[-1]:] if "\u25cf shell" in line]
if stale:
    raise SystemExit("completed work remained after status: %r" % stale)
EOF

# The record is untouched: every call still answered the model.
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'EOF' || fail "the session record changed"
import json
import sys

last = json.loads(open(sys.argv[1]).read().splitlines()[-1])
results = [m["content"] for m in last["body"]["messages"]
           if m.get("role") == "tool"]
if len(results) < 3:
    raise SystemExit("the driving calls were not recorded: %d" % len(results))
if not any("FROM-SESSION" in r for r in results):
    raise SystemExit("what the shell answered was not recorded")
EOF

mock_stop 6

# The margin is the configured one.
mock_start shell_session.json
pty_run "$TEST_DIR/margin.out" \
    "$FYAI_BIN" -b main -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set 'display/session_margin="[] "' \
    --set tools=true --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
rows: 60
steps:
  - type: drive the shell
  # The mock holds the read of the screen until the live tile shows the echo.
  - wait-screen: "echo FROM-SESSION"
    timeout: session
  - touch: "${TEST_DIR}/read-screen"
  - wait-screen: done.
    timeout: session
  - wait-screen: "[] PIPE-B"
PTY

"$PYTHON" - "$TEST_DIR/margin.out" <<'EOF' || fail "the margin is not configurable"
import re
import sys

plain = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"",
               open(sys.argv[1], "rb").read())
if not re.search(rb"\[\] [^\n]*FROM-SESSION", plain):
    raise SystemExit("the configured margin was not used")
EOF

mock_stop 6
pass
