#!/bin/bash
# SPDX-License-Identifier: MIT
# An interactive session that opened before the generator attached: the
# server tells it of the source, so the event that arrives in the session
# comes with `mcp__slack__reply`, the model calls it, and the call comes to the
# handler of the generator with the arguments that the event bound.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_attach_session.json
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

# The user opens the branch of the conversation by hand.
pty_run "$TEST_DIR/user.out" "$FYAI_BIN" -b rooms/r1 -i 8<&- <<PTY &
steps:
  - wait-screen: "Handled."
    timeout: session
PTY
user=$!

deadline=$((SECONDS + 30 * FYAI_TIMEOUT_SCALE))
until "$FYAI_BIN" session list 2>/dev/null | grep -q 'rooms/r1'; do
	[ "$SECONDS" -lt "$deadline" ] || fail "the session did not register: $("$FYAI_BIN" session list 2>&1)"
	sleep 0.1
done

SYNC="$HOME/sync"
mkdir -p "$SYNC"
# The generator attaches and holds its event.
"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_tools.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/tools.log" "$FYAI_TIMEOUT_SCALE" "$SYNC/go" >"$TEST_DIR/tools.out" 2>&1 &
gen=$!
until grep -q attached "$TEST_DIR/tools.log" 2>/dev/null; do
	[ "$SECONDS" -lt "$deadline" ] || fail "the generator did not attach: $(cat "$TEST_DIR/tools.out")"
	sleep 0.1
done
# The session adds the tunnel when the server tells it of the source. A
# request of the model that lists the tool says that it did.
until tail -n 1 "$TEST_DIR/requests.jsonl" 2>/dev/null | grep -q mcp__slack__reply; do
	[ "$SECONDS" -lt "$deadline" ] || fail "the session did not get the tool"
	"$FYAI_BIN" session send rooms/r1 ping >/dev/null 2>&1 || true
	sleep 0.2
done
touch "$SYNC/go"
wait "$gen" || fail "the generator did not finish: $(cat "$TEST_DIR/tools.out") $(cat "$TEST_DIR/tools.log" 2>/dev/null)"
wait "$user" || fail "the session did not show the answer: $(tail -c 2000 "$TEST_DIR/user.out")"

"$PYTHON" -I - "$TEST_DIR/tools.log" "$TEST_DIR/requests.jsonl" <<'PY' || fail "the tool did not reach the session: $(cat "$TEST_DIR/tools.log")"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
assert not any("timeout" in r for r in rows), rows
calls = [r["call"] for r in rows if "call" in r]
assert calls == [{"room": "r1", "text": "answer one"}], calls
acks = [r["ack"] for r in rows if "ack" in r]
assert acks and acks[0]["id"] == "t1" and acks[0]["branch"] == "rooms/r1", acks
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
ask = [r for r in reqs if "hello tools" in json.dumps(r["messages"])][0]
names = {t["function"]["name"] for t in ask.get("tools", [])}
assert "mcp__slack__reply" in names, sorted(names)
PY
pass
