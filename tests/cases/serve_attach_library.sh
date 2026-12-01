#!/bin/bash
# SPDX-License-Identifier: MIT
# An event generator written with the Python library (python/fyai_source.py)
# attaches to the project server: the library says hello, attaches, answers
# the owner, and sends events within the credit; the callbacks see the ack with
# its cursor and the branch of the room, and the rejections with their reasons;
# a generator that started again, with a queue that holds an event that fyai
# has, does not send that one, because the cursor of the attach says so.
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
    slack:
      attach: true
      route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_lib.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/lib.log" "$FYAI_TIMEOUT_SCALE" >"$TEST_DIR/lib.out" 2>&1 ||
	fail "the generator did not finish: $(cat "$TEST_DIR/lib.out") $(cat "$TEST_DIR/lib.log" 2>/dev/null)"

"$PYTHON" -I - "$TEST_DIR/lib.log" <<'PY' || fail "the library did not behave as expected: $(cat "$TEST_DIR/lib.log")"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
def of(key):
    return [r[key] for r in rows if key in r]
acks = {a["id"]: a for a in of("ack")}
rejected = {r["id"]: r["problems"] for r in of("rejected")}
# The good event: its cursor and the branch of its room come back.
assert acks["e1"]["cursor"] == "c1" and acks["e1"]["branch"] == "rooms/r1", acks
# The bad ones: the reasons of the owner.
assert set(rejected) == {"e2", "e3", "e4"}, rejected
assert any("type" in p for p in rejected["e2"]), rejected
assert any("unknown kind" in p for p in rejected["e3"]), rejected
assert rejected["e4"], rejected
# The attach again: the cursor says fyai has e5, which the queue held, so only
# e6 was sent (and acknowledged).
reattached = of("reattached")[0]
assert reattached["cursor"] == "c5", reattached
resume = of("resume")[-1]
assert resume["forgotten"] == ["e5"], resume
assert "e6" in acks and acks["e6"]["cursor"] == "c6", acks
assert any(r.get("done") for r in rows), rows
PY

"$PYTHON" -I - "$TEST_DIR/requests.jsonl" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "a message reached its room twice, or not at all"
import json, sys, time
path, deadline = sys.argv[1], time.monotonic() + float(sys.argv[2])
def users(r):
    return [m["content"] for m in r["messages"]
            if m.get("role") == "user" and isinstance(m.get("content"), str)]
while time.monotonic() < deadline:
    try:
        reqs = [json.loads(l)["body"] for l in open(path)]
    except FileNotFoundError:
        reqs = []
    last = [r for r in reqs if any("hello six" in u for u in users(r))]
    if last:
        us = users(last[-1])
        for want in ("hello one", "hello five", "hello six"):
            n = sum(want in u for u in us)
            assert n == 1, (want, n, us)
        sys.exit(0)
    time.sleep(0.05)
sys.exit(1)
PY
pass
