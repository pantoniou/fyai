#!/bin/bash
# SPDX-License-Identifier: MIT
# A notice that a turn raises, here a sub-agent that outlives its advisory
# limit, is shown in the notice panel under a heading. It is not drawn into the
# transcript as a bare row, where it would read as a part of the conversation.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# The limit is advisory, so a sub-agent that outlives it by any time raises the
# notice when it completes. A limit of 1 ms spares the case a command that
# runs for longer than a real limit, and the wait for it.
"$PYTHON" - "$SCENARIOS_DIR/agent_tool_responses.json" \
    "$TEST_DIR/quick-agent.json" <<'PY'
import json
import sys

scenario = json.load(open(sys.argv[1]))
shell = scenario["steps"][1]["response"]["output"][0]["action"]
shell["commands"] = ["printf '\\141gent-was-here\\n'"]
with open(sys.argv[2], "w") as out:
    json.dump(scenario, out)
PY

for screen in fullscreen; do
	mock_start "$TEST_DIR/quick-agent.json"
	export screen
	pty_run "$TEST_DIR/pty-$screen.out" \
	    "$FYAI_BIN" -k test-key --theme dark \
	    --set display/markdown=true --set display/stream=false \
	    --set "display/screen=$screen" --set display/tool_display=inline \
	    --set display/notice_output=pane \
	    --set tools=true --set api=responses --set builtin_shell=true \
	    --set agent/timeout_ms=1 \
	    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: delegate a greeting to a sub-agent
  - wait: delegate a
    timeout: session
  - wait-screen: Delegated and done.
  - wait-screen: advisory
  - snapshot: "${TEST_DIR}/live-${screen}.out"
PTY
	mock_stop 4

	"$PYTHON" - "$TEST_DIR/live-$screen.out" "$TESTS_DIR" <<'PY' ||
import sys

sys.path.insert(0, sys.argv[2])
from screen import Screen

s = Screen(30, 100)
s.feed(open(sys.argv[1], "rb").read())
rows = [r.rstrip() for r in s.display() if r.strip()]
text = "\n".join(rows)
note = next((i for i, r in enumerate(rows) if "advisory" in r), None)
if note is None:
    raise SystemExit("no notice on screen:\n" + text)
# The panel shows the cause, without the module that raised it.
if "tools: " in rows[note]:
    raise SystemExit("the notice shows its module prefix:\n" + text)
# The panel names what it shows: on the row of the notice, or above it.
if not any("notice" in r for r in rows[max(0, note - 1):note + 1]):
    raise SystemExit("the notice has no heading, it is a row of the "
                     "transcript:\n" + text)
PY
		fail "the notice of the turn is not in the panel ($screen)"
done

# A session can place the same notice below its transcript instead of opening
# the fullscreen popup.
mock_start "$TEST_DIR/quick-agent.json"
pty_run "$TEST_DIR/pty-transcript.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set display/screen=fullscreen \
    --set display/tool_display=inline --set tools=true --set api=responses \
    --set builtin_shell=true --set agent/timeout_ms=1 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: delegate a greeting to a sub-agent
  - wait: delegate a
    timeout: session
  - wait-screen: Delegated and done.
  - wait-screen: advisory
  - snapshot: "${TEST_DIR}/transcript-notice.out"
PTY
mock_stop 4

"$PYTHON" - "$TEST_DIR/transcript-notice.out" "$TESTS_DIR" <<'PY' ||
import sys

sys.path.insert(0, sys.argv[2])
from screen import Screen

s = Screen(30, 100)
s.feed(open(sys.argv[1], "rb").read())
rows = [r.rstrip() for r in s.display()]
text = "\n".join(rows)
if "advisory" not in text or "notice" not in text:
    raise SystemExit("headed notice missing from transcript:\n" + text)
if any(" popup " in r.lower() for r in rows):
    raise SystemExit("notice opened a popup:\n" + text)
PY
	fail "the notice did not reach the transcript"

pass
