#!/bin/bash
# SPDX-License-Identifier: MIT
# The tools of a generator that attached: the member of a conversation lists
# `mcp__slack__reply`, the model calls it, the call comes to the handler of
# the generator with the arguments that the kind of the event binds (`room`
# from the event), and the result returns to the model.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_attach_tools.json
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
sources:
  slack:
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_tools.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/tools.log" "$FYAI_TIMEOUT_SCALE" >"$TEST_DIR/tools.out" 2>&1 ||
	fail "the generator did not finish: $(cat "$TEST_DIR/tools.out") $(cat "$TEST_DIR/tools.log" 2>/dev/null)"

"$PYTHON" -I - "$TEST_DIR/tools.log" "$TEST_DIR/requests.jsonl" "$((30 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "the tool of the attached source did not work: $(cat "$TEST_DIR/tools.log")"
import json, sys, time
rows = [json.loads(l) for l in open(sys.argv[1])]
assert not any("timeout" in r for r in rows), rows
calls = [r["call"] for r in rows if "call" in r]
# The call reached the generator, with the argument that the event bound.
assert calls == [{"room": "r1", "text": "answer one"}], calls
acks = [r["ack"] for r in rows if "ack" in r]
assert acks and acks[0]["id"] == "t1" and acks[0]["branch"] == "rooms/r1", acks
# The member listed the tool in its first request, and the model reads the
# result of the call in a later one.
deadline = time.monotonic() + float(sys.argv[3])
while True:
    try:
        reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
    except FileNotFoundError:
        reqs = []
    if reqs:
        first = {t["function"]["name"] for t in reqs[0].get("tools", [])}
        assert "mcp__slack__reply" in first, sorted(first)
        if any("tool-replied" in json.dumps(r["messages"]) for r in reqs):
            break
    assert time.monotonic() < deadline, "the model never read the result"
    time.sleep(0.05)
PY
pass
