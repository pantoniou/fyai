#!/bin/bash
# SPDX-License-Identifier: MIT
# A line source routes its lines to conversations as any event source does:
# `conversation` names the value of each JSON line that is its conversation,
# and the route puts the branches below its prefix (`branch`). The root
# session of the project server runs the source; each room gets a member of
# its own. A line whose value makes no branch name is rejected, not routed.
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

printf '%s\n' '{"room": "r1", "text": "hello one"}' \
	      '{"room": "bad name", "text": "never routed"}' \
	      '{"room": "r2", "text": "hello two"}' \
	      '{"room": "r1", "text": "again one"}' >"$TEST_DIR/inbox.jsonl"
cat >"$TEST_DIR/serve.yaml" <<YAML
mcp:
  enabled: true
  servers:
    inbox:
      lines: cat '$TEST_DIR/inbox.jsonl'
      kind: message
      json: true
      conversation: /room
      route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# Wait for three turns: two in r1, one in r2.
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "the lines did not reach their rooms"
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
    if any("again one" in t for t in texts) and any("hello two" in t for t in texts):
        assert all("never routed" not in t for t in texts), texts
        assert all("hello two" not in t for t in texts if "hello one" in t), texts
        assert any("hello one" in t for t in texts if "again one" in t), texts
        sys.exit(0)
    time.sleep(0.05)
sys.exit(1)
PY

"$FYAI_BIN" branch list >"$TEST_DIR/branches.out" 2>&1
grep -q 'rooms/r1' "$TEST_DIR/branches.out" && grep -q 'rooms/r2' "$TEST_DIR/branches.out" &&
	[ "$(grep -c 'rooms/' "$TEST_DIR/branches.out")" -eq 2 ] ||
	fail "expected the branches of two rooms: $(cat "$TEST_DIR/branches.out")"
pass
