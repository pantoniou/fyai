#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the delegated-agent label and the terminal it renders into.
#
# A sub-agent has a terminal of its own and draws its work there: its tool
# call and what the tool answered. The parent interprets that terminal and
# shows it in the band, behind the margin - the same way it shows a shell
# session, and not a rendering of its own.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_tool_responses.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=true --set api=responses --set builtin_shell=true \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY'
snapshot: "${TEST_DIR}/snapshot.out"
steps:
  - type: delegate a greeting to a sub-agent
  - wait: printf
    timeout: 8
  - wait: Delegated and done.
    timeout: session
  - type: "/status"
  - wait-screen: "● status"
PTY

"$PYTHON" - "$TEST_DIR/pty.out" <<'EOF' || \
    fail "agent presentation is wrong"
import os
import re
import sys

sys.path.insert(0, os.environ["TESTS_DIR"])
from screen import Screen

data = open(sys.argv[1], "rb").read()
# The sub-agent's terminal is drawn cell by cell, and the compositor writes
# only the cells that changed: a word can reach the capture in pieces, from
# several frames. What was on screen is the reading, not the byte stream.
# A sub-agent has a screen, and a screen is drawn over: what it showed while
# it worked is not all still there at the end. The reading is what was on it,
# so the capture is replayed and every state of it is read.
screen = Screen(30, 100)
seen = []
for i in range(0, len(data), 256):
    screen.feed(data[i:i + 256])
    seen.extend(screen.lines())
seen.extend(screen.lines())
shown = "\n".join(seen)

# The delegation is labelled by its name and short description, not the task.
if "[greeter]" not in shown:
    raise SystemExit("agent name annotation missing from the label")
if "greet and report" not in shown:
    raise SystemExit("agent description missing from the label")

# Require the sub-agent call and result on its terminal screen.
if "printf" not in shown:
    raise SystemExit("the sub-agent's tool call was not shown")
if "agent-was-here" not in shown:
    raise SystemExit("the sub-agent's own screen was not shown")
# Require the sub-agent screen below its tile title.
title = [l for l in seen if l.lstrip().startswith("\u25cf agent [greeter]")]
if not title:
    raise SystemExit("the tile of the sub-agent has no title row")
# The tile header names the session beside the description: the branch
# leaf, the model, and the session id. Unknown fields stay out.
headed = [l for l in title if "greeter" in l and "greet and report" in l]
if not headed:
    raise SystemExit("the tile header lost the agent description")
if not any("mock-model" in l for l in headed):
    raise SystemExit("the tile header misses the session model")
if not any(re.search(r"#\d+", l) for l in headed):
    raise SystemExit("the tile header misses the session id")
at = title[0].index("agent [greeter]")
# The task is the first message of the sub-agent: its tile shows it, under
# the title. The transcript of the parent does not.
for l in seen:
    if "print a greeting with the shell" not in l:
        continue
    if l[:at].strip() or len(l) - len(l.lstrip()) < at:
        raise SystemExit("agent task prose leaked into the transcript: %r" % l)
for l in seen:
    if "printf" not in l and "agent-was-here" not in l:
        continue
    if l[:at].strip():
        raise SystemExit("the gutter of the tile is not blank: %r" % l)
    if len(l) - len(l.lstrip()) < at:
        raise SystemExit("a screen row does not stand under the title: %r" % l)

if "Delegated and done." not in shown:
    raise SystemExit("parent final answer missing")
EOF

"$PYTHON" "$TESTS_DIR/assert_work_retired.py" \
    "$TEST_DIR/snapshot.out" "● agent" || fail "completed agent remained in the work pane"

mock_stop 4
pass
