#!/bin/bash
# SPDX-License-Identifier: MIT
# An event source in the root session of the project server (`fyai -b owner
# serve`): each conversation of its events runs in a member on a branch of
# its own, conv/CHANNEL/TS as the source names it, forked from the template
# branch without its conversation; the events of one conversation reach the
# same branch, and the source gets the acknowledgement of each event, with the
# branch, after its member published the turn. A member answers through the
# server and the owner: its reply reaches the source with the channel and
# thread that the event binds, only for an event of its own conversation, and
# for its newest one when the model names none. A member does not start the
# source of the configuration: the owner gives it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conversation.json
export MOCK_KEY=test-key
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create template >/dev/null 2>&1) ||
	fail "cannot make the project and its template"

# Two events of one conversation (the same channel and ts) and one of another.
cat >"$TEST_DIR/on-list.jsonl" <<'JSON'
{"kind": "message", "id": "C1/1.1", "cursor": "c1", "data": {"user": "U1", "channel": "C1", "ts": "1.1", "text": "first alpha"}}
{"kind": "message", "id": "C1/2.1", "cursor": "c2", "data": {"user": "U1", "channel": "C1", "ts": "2.1", "text": "only beta"}}
{"kind": "message", "id": "C1/1.1-again", "cursor": "c3", "data": {"user": "U1", "channel": "C1", "ts": "1.1", "text": "second alpha"}}
JSON
cat >"$TEST_DIR/serve.yaml" <<YAML
mcp:
  enabled: true
  servers:
    src:
      transport: stdio
      command: '$PYTHON'
      args: ['$TESTS_DIR/mock/mock_mcp_events.py']
      env: {MCP_EVENTS_LOG: '$EVENTS_LOG', MCP_EVENTS_ON_LIST: '$TEST_DIR/on-list.jsonl'}
      events: true
      route: [{do: {wake: branch-per-conversation, from: template}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# Wait until the source holds the acknowledgement of each of the three events.
"$PYTHON" -I - "$EVENTS_LOG" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "the events were not all acknowledged"
import json, sys, time

path, deadline = sys.argv[1], time.monotonic() + float(sys.argv[2])
want = {"C1/1.1", "C1/2.1", "C1/1.1-again"}
while time.monotonic() < deadline:
    try:
        got = {r["params"]["eventId"] for r in map(json.loads, open(path))
               if r.get("method") == "notifications/io.github.pantoniou.fyai/outcome"
               and r["params"]["outcome"] == "published"}
    except FileNotFoundError:
        got = set()
    if want <= got:
        sys.exit(0)
    time.sleep(0.05)
sys.exit(1)
PY

"$FYAI_BIN" branch list >"$TEST_DIR/branches.out" 2>&1
[ "$(grep -c 'conv/' "$TEST_DIR/branches.out")" -eq 2 ] &&
	grep -q 'conv/C1/1\.1' "$TEST_DIR/branches.out" &&
	grep -q 'conv/C1/2\.1' "$TEST_DIR/branches.out" ||
	fail "expected two conversation branches: $(cat "$TEST_DIR/branches.out")"
grep -q "the root session on 'owner'" .fyai/logs/serve.log ||
	fail "no root session: $(cat .fyai/logs/serve.log)"

# The acknowledgements name the branches; one source ran, in the owner.
"$PYTHON" -I - "$EVENTS_LOG" <<'PY' || fail "the acknowledgements do not name the branches"
import json, sys

rows = [json.loads(l) for l in open(sys.argv[1])]
acks = {r["params"]["eventId"]: r["params"].get("branch") for r in rows
        if r.get("method") == "notifications/io.github.pantoniou.fyai/outcome"
        and r["params"]["outcome"] == "published"}
assert acks["C1/1.1"] == "conv/C1/1.1", acks
assert acks["C1/2.1"] == "conv/C1/2.1", acks
assert acks["C1/1.1-again"] == "conv/C1/1.1", acks
inits = [r for r in rows if r.get("method") == "server/discover"]
assert len(inits) == 1, inits
PY

# The replies of the workers reach the source through the server, with the
# arguments that the event binds filled in: the model gave only text and event.
"$PYTHON" - "$EVENTS_LOG" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "the replies did not reach the source"
import json, sys, time

path, deadline = sys.argv[1], time.monotonic() + float(sys.argv[2])
want = {("C1", "1.1", "alpha done"), ("C1", "2.1", "beta done"),
        ("C1", "1.1", "again")}
while True:
    try:
        rows = [json.loads(l) for l in open(path)]
    except FileNotFoundError:
        rows = []
    got = {(a.get("channel"), a.get("thread_ts"), a.get("text"))
           for a in (r["params"]["arguments"] for r in rows
                     if r.get("method") == "tools/call" and
                     r["params"]["name"] == "reply")}
    if want <= got:
        # The beta worker named the event of alpha first: it was refused.
        assert ("C1", "1.1", "cross") not in got, got
        break
    if time.monotonic() > deadline:
        sys.exit("replies seen: %r" % sorted(got, key=str))
    time.sleep(0.05)
PY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the events did not reach the right conversations"
import json, sys

reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
def text(r):
    return "\n".join(m["content"] for m in r["messages"]
                     if m.get("role") == "user" and isinstance(m.get("content"), str))
texts = [text(r) for r in reqs]
alpha = [t for t in texts if "first alpha" in t]
beta = [t for t in texts if "only beta" in t]
assert alpha and beta, texts
# A conversation sees its own events, never those of another.
assert all("only beta" not in t for t in alpha), alpha
assert all("first alpha" not in t and "second alpha" not in t for t in beta), beta
assert any("second alpha" in t for t in texts), texts
PY
pass
