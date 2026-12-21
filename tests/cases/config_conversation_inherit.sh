#!/bin/bash
# SPDX-License-Identifier: MIT
# A conversation branch that a route makes has the configuration of the
# template that it forks from, not the root session's: the temperature of
# the template is in the requests of the member, and the stored configuration
# of the branch is the template's.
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
	"$FYAI_BIN" branch create template >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create owner >/dev/null 2>&1 &&
	"$FYAI_BIN" -b template config set temperature 0.33 >/dev/null 2>&1 &&
	"$FYAI_BIN" -b owner config set temperature 0.77 >/dev/null 2>&1) ||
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


# The branch of a conversation stores the configuration of its template.
"$FYAI_BIN" -b conv/C1/2.1 config get temperature >"$TEST_DIR/temp.out" 2>&1 ||
	fail "cannot read the configuration of the conversation: $(cat "$TEST_DIR/temp.out")"
grep -q '0\.33' "$TEST_DIR/temp.out" && ! grep -q '0\.77' "$TEST_DIR/temp.out" ||
	fail "the conversation does not have the template's temperature: $(cat "$TEST_DIR/temp.out")"
# And the members ran under it: every request of the models has it.
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "a member ran under another configuration"
import json, sys

temps = {json.loads(l)["body"].get("temperature") for l in open(sys.argv[1])}
assert temps == {0.33}, temps
PY
pass
