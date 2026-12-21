#!/bin/bash
# SPDX-License-Identifier: MIT
# An event generator that attaches to the project server is an event source of
# the root session: it says hello, attaches the source `slack`, and speaks the
# MCP messages of the Events extension in fyai_source_mcp frames. Its
# events pass the checks of any source (a bad one comes back rejected with the
# reason), the route of the entry of its name sends a good one to the
# conversation of its room, and the ack carries the cursor and the branch. A
# second source of the name is refused while the first is attached, as is the
# name of a server that the configuration gives to fyai, and the name is free
# when the first goes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_lines_conversation.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create template >/dev/null 2>&1) ||
	fail "cannot make the project and its template"

cat >"$TEST_DIR/serve.yaml" <<YAML
mcp:
  enabled: true
  servers:
    fixed:
      enabled: false
      command: "true"
    slack:
      attach: true
      route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_source.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/attach.log" "$FYAI_TIMEOUT_SCALE" >"$TEST_DIR/attach.out" 2>&1 ||
	fail "the generator did not finish: $(cat "$TEST_DIR/attach.out") $(cat "$TEST_DIR/attach.log" 2>/dev/null)"

"$PYTHON" -I - "$TEST_DIR/attach.log" <<'PY' || fail "the attach did not go as expected: $(cat "$TEST_DIR/attach.log")"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
def first(key):
    return next(r[key] for r in rows if key in r)
got = [r["got"] for r in rows if "got" in r]
# The attach is accepted, and the owner offered the extension.
assert first("attached")["name"] == "slack", rows
assert first("offered") is True, rows
# An attached source has no configured roots: it gets the working directory.
roots = [m for m in got if m.get("id") == "roots-1"][0]["result"]["roots"]
assert len(roots) == 1 and roots[0]["uri"].endswith("/a"), roots
# The owner asked what a source asks: discover, tools, the types, the stream.
methods = [m.get("method") for m in got]
for want in ("server/discover", "tools/list", "events/list", "events/stream"):
    assert want in methods, (want, methods)
# A bad event is rejected with its reason, and the one of a name no branch can
# have; an unknown kind too.
OUT = "notifications/io.github.pantoniou.fyai/outcome"
rejected = {m["params"]["eventId"]: m["params"] for m in got
            if m.get("method") == OUT and m["params"]["outcome"] == "rejected"}
assert set(rejected) == {"e2", "e3", "e4"}, rejected
assert any("type" in p for p in rejected["e2"]["problems"]), rejected
assert any("unknown kind" in p for p in rejected["e3"]["problems"]), rejected
# The good event is acknowledged with its cursor and the branch of its room.
acks = [m["params"] for m in got if m.get("method") == OUT
        and m["params"].get("eventId") == "e1"
        and m["params"]["outcome"] == "published"]
assert acks and acks[0]["cursor"] == "c1" and acks[0]["branch"] == "rooms/r1", acks
# The name is held while the first is attached, and free when it goes.
assert "runs already" in first("duplicate")["error"], rows
assert "configured server" in first("configured")["error"], rows
assert first("reattached")["subtype"] == "success", rows
PY

# The event reached the conversation of its room, as a turn of the model.
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "the event did not reach its room"
import json, sys, time
path, deadline = sys.argv[1], time.monotonic() + float(sys.argv[2])
while time.monotonic() < deadline:
    try:
        reqs = [json.loads(l)["body"] for l in open(path)]
    except FileNotFoundError:
        reqs = []
    texts = ["\n".join(m["content"] for m in r["messages"]
                       if m.get("role") == "user" and isinstance(m.get("content"), str))
             for r in reqs]
    if any("hello one" in t for t in texts):
        assert all("never routed" not in t for t in texts)
        sys.exit(0)
    time.sleep(0.05)
sys.exit(1)
PY
"$FYAI_BIN" branch list 2>&1 | grep -q 'rooms/r1' || fail "no branch for the room"
pass
