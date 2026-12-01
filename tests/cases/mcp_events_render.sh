#!/bin/bash
# SPDX-License-Identifier: MIT
# How the transcript draws an event and an MCP call: the data of an event as
# YAML under the title and the wrapped text of its kind's render template, the
# arguments and the JSON result of an MCP tool as YAML. The model gets its
# text as before, with the template in the frame only for a kind that has one.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_events.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"
TEXT='alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega'
export MCP_EVENTS_RENDER='{"title":"{user} in {channel}","text":"text","hide":["ts"]}'
export MCP_EVENTS_TEXT="$TEXT"
export MCP_EVENTS_JSON_RESULT=1

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set display/markdown=true --set mcp/enabled=true \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG', MCP_EVENTS_RENDER: '$MCP_EVENTS_RENDER', MCP_EVENTS_TEXT: '$TEXT', MCP_EVENTS_JSON_RESULT: '1'}, cwd: '$TEST_DIR', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/pty.out" <<'PY' || fail "the transcript does not draw the event and the call as YAML"
import re, sys
raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()
text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", raw)
# The event: a title from the template, the text as rows, the rest as YAML.
assert "U0OWNER in C0123" in text, text
assert "channel: C0123" in text and "user: U0OWNER" in text, text
assert "ts: 1.1" not in text, text            # hidden by the template
assert '{"user"' not in text, text            # no line of JSON
rows = [l.strip() for l in text.splitlines() if "alpha beta" in l or "omega" in l]
rows = list(dict.fromkeys(rows))              # the card is drawn again on a repaint
assert len(rows) == 2 and "omega" not in rows[0] and "omega" in rows[1], rows
# The call: the arguments one key to a row. The result: YAML, not JSON.
assert "text: hello" in text, text
assert '{"text":"hello"}' not in text, text
# (The result folds at a row, as results do, and a long value is folded to the
# card: it is not cut at the edge of the screen.)
assert "echo: hello" in text and "items:" in text, text
# The transcript is drawn again when the session ends: the result is the same
# YAML there, not the JSON of the stored result cut at the edge.
assert '{"echo"' not in text, text
assert text.count("echo: hello") >= 2, text
# No label of a language on the card, and a value that is no mapping reads
# as text.
assert "\u2500\u2500 YAML" not in text, text
assert any(l.strip().endswith("a short note") for l in text.splitlines()), text
assert any(l.strip().startswith("terminal of 80 columns") for l in text.splitlines()), text
PY

# The model gets the frame with the template of the kind that has one, and
# the frame as before for the kind that has none.
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the frames of the events are not as expected"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[1]["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
frame = '<external-data source="src" kind="message" id="C0123/1.1" render=\''
assert frame in text, text
attr = text.split(frame, 1)[1].split("'>", 1)[0]
assert json.loads(attr) == {"title": "{user} in {channel}", "text": "text",
                            "hide": ["ts"]}, attr
assert '<external-data source="src" kind="note" id="note-1">' in text, text
PY

# Without Markdown the transcript is as it was: the text of the event, the
# JSON of its data, and the arguments of the call as one line of JSON.
mock_start mcp_events.json
rm -f "$EVENTS_LOG"
pty_run "$TEST_DIR/plain.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set display/markdown=false --set mcp/enabled=true \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '$EVENTS_LOG', MCP_EVENTS_RENDER: '$MCP_EVENTS_RENDER', MCP_EVENTS_TEXT: '$TEXT', MCP_EVENTS_JSON_RESULT: '1'}, cwd: '$TEST_DIR', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY
"$PYTHON" - "$TEST_DIR/plain.out" <<'PY' || fail "without Markdown the transcript changed"
import re, sys
raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()
text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", raw)
assert "[event 'src/message'] C0123/1.1" in text, text
assert '"user": "U0OWNER"' in text, text
assert "U0OWNER in C0123" not in text and "user: U0OWNER" not in text, text
PY
