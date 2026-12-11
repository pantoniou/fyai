#!/bin/bash
# SPDX-License-Identifier: MIT
# The diff of a call stays on the screen when the turn ends in a session that
# mirrors the worker: the turns stored by then lack the display output of the
# document, which the worker stores when it ends it. A frame that drew them
# showed the call without its diff until the turns that hold it arrived.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unset FYAI_TEST_NO_HOST_WARNINGS
# The answer comes late: the call ended and its rows were drawn before it.
cat > "$TEST_DIR/scenario.json" <<'JSON'
{"processes": [{"replies": [
  {"blocks": [{"text": "Making it."},
              {"tool": "exec_command", "id": "toolu_a",
               "input": {"command": "echo made-line > made.txt"}}]},
  {"delay": 0.8, "blocks": [{"text": "All done."}]}
]}]}
JSON
fake_claude_install "$TEST_DIR/scenario.json"

IGNORE='view/ignore=["port","served","mock.log","requests.jsonl","stdout","stderr","out","err","tmp","config.yaml","*.out","*.json","bin","*.log","scenario.json","recordings"]'
for screen in primary fullscreen; do
    rm -f made.txt
    pty_run "$TEST_DIR/$screen.out" "$FYAI_BIN" -k test-key --theme dark \
        --set api=claude-code --set "claude_code/command=$FAKE_CLAUDE" \
        --set display/markdown=true --set display/stream=true \
        --set display/screen=$screen --set tools=true \
        --set view/tool_diff=true --set "$IGNORE" -i <<PTY
rows: 50
cols: 100
steps:
  - type: make a file
  - wait-screen: "+made-line"
  - wait-screen: All done.
PTY
    "$PYTHON" - "$TEST_DIR/$screen.out" "$TESTS_DIR" <<'PY' ||
import sys

sys.path.insert(0, sys.argv[2])
from screen import Screen

END = b"\x1b[?2026l"
screen = Screen(50, 100)
seen = False
for n, part in enumerate(open(sys.argv[1], "rb").read().split(END)):
    screen.feed(part + END)
    text = "\n".join(screen.lines())
    if "+made-line" in text:
        seen = True
    elif seen:
        raise SystemExit("frame %d lost the diff:\n%s" % (n, text))
if not seen:
    raise SystemExit("the diff was never on the screen")
PY
        fail "$screen: the diff left the screen when the turn ended"
done

pass
