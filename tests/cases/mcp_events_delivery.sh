#!/bin/bash
# SPDX-License-Identifier: MIT
# The Events extension on a modern stdio server: the client declares it, lists
# the types with events/list, subscribes with events/stream, and takes the
# notifications as events: a good one reaches the model as external data, one
# that fails its payloadSchema and a resend do not. The server declares the
# delivery extension, so it learns the outcomes: note-1 published, note-2
# rejected.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mode=push
mock_start mcp_events.json
LOG="$TEST_DIR/events-std.jsonl"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true --set mcp/protocol=modern \
    --set "mcp/servers/src={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_events_std.py'], env: {MCP_EVENTS_DELIVERY: '1', MCP_EVENTS_LOG: '$LOG', MCP_EVENTS_MODE: '$mode'}, cwd: '$TEST_DIR', events: true}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events did not reach the model as expected"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[-1]["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert "[event 'src/note'] note-1" in text, text
assert '<external-data source="src" kind="note" id="note-1">' in text, text
assert "note-2" not in text, text
assert text.count("note-1") == 2, text   # header and frame; once
PY

"$PYTHON" - "$LOG" "$mode" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
methods = [r["method"] for r in rows]
disc = rows[0]
ext = disc["params"]["_meta"]["io.modelcontextprotocol/clientCapabilities"]["extensions"]
assert "io.modelcontextprotocol/events" in ext, ext
first = min(methods.index(m) for m in ("events/stream", "events/poll") if m in methods)
assert methods.index("events/list") < first, methods
mode = sys.argv[2]
if mode == "poll":
    assert "events/stream" not in methods, methods
    poll = [r for r in rows if r["method"] == "events/poll"][0]["params"]
    assert poll["name"] == "note" and poll["cursor"] is None, poll
    assert [r["params"]["cursor"] for r in rows if r["method"] == "events/poll"][1] == "p0"
else:
    stream = [r for r in rows if r["method"] == "events/stream"][0]["params"]
    assert stream["name"] == "note" and stream["arguments"] == {}, stream
    assert stream["heartbeatMs"] == 30000 and stream["cursor"] is None, stream
if mode == "terminate":
    assert methods.count("events/stream") >= 2, methods
assert not any(m.startswith("notifications/fyai") for m in methods), methods
assert "io.github.pantoniou.fyai/delivery" in ext, ext
out = {r["params"]["eventId"]: r["params"] for r in rows
       if r["method"] == "notifications/io.github.pantoniou.fyai/outcome"
       and r["params"]["outcome"] in ("published", "rejected")}
assert out["note-1"]["outcome"] == "published", out
assert out["note-2"]["outcome"] == "rejected" and out["note-2"]["problems"], out
PY
mock_stop 2
pass
