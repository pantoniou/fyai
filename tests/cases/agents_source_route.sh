#!/bin/bash
# SPDX-License-Identifier: MIT
# A message that a session or the user sends is an event of the source
# `agents`: a route of `agents.events` that drops it fails the send with the
# reason, with or without --wait, and the principal is the sender as the
# server knows it. A client outside the sessions of the server is `user`
# whatever it says in --from; a tool that a session runs is the session
# whatever it says.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# The tool runs the binary by its path.
sed "s#@FYAI_BIN@#$FYAI_BIN#" "$SCENARIOS_DIR/agents_source_route.json" >"$TEST_DIR/scenario.json"
mock_start "$TEST_DIR/scenario.json"
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set tools=true
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
# Drop what the session main sends, and one text, whoever sends it.
"$FYAI_BIN" config set agents/events/route \
	'[{when: {properties: {principal: {const: ".:main"}}}, do: drop},
	  {when: {properties: {data: {properties: {text: {const: "secret plan"}}}}}, do: drop}]' \
	>/dev/null 2>&1 || fail "cannot set the route of the agents events"
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# A message that the route lets through reaches the model; the command
# reports that it was accepted.
run_fyai session send stored Hello from the terminal
assert_status 0
grep -q "sent to" "$TEST_DIR/stdout" ||
	fail "the send did not report: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"

# A message that the route drops fails the send with the reason, whether the
# command waits for the publish or not.
run_fyai session send stored secret plan
assert_status_nonzero
grep -q "dropped by a route of agents.events" "$TEST_DIR/stderr" ||
	fail "no reason: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"
run_fyai session send --wait stored secret plan
assert_status_nonzero
grep -q "dropped by a route of agents.events" "$TEST_DIR/stderr" ||
	fail "no reason with --wait: $(cat "$TEST_DIR/stdout" "$TEST_DIR/stderr")"

# The terminal says it is main: the server knows it is not a session, so the
# route that drops main does not drop it. The name that the model reads is
# what it said.
run_fyai session send --from .:main stored I say I am main
assert_status 0

# A tool that the session main runs says it is the user; the server knows it
# runs below the session main, so the route drops it.
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --set sandbox_profile=none -b main -i <<'PTY'
steps:
  - type: Send it
  - wait-screen: "Sender done."
    timeout: session
PTY
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the requests are not as expected"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
texts = ["\n".join(m["content"] for m in r["messages"]
                   if isinstance(m.get("content"), str)) for r in reqs]
# What reached the member.
assert any("[message 'user']\nHello from the terminal" in t for t in texts), texts
assert any("[message '.:main']\nI say I am main" in t for t in texts), texts
assert not any("secret plan" in t for t in texts), "a dropped message arrived"
assert not any("spoofed hello" in t.split("send-exit=")[-1] for t in texts
               if "[message" in t), "the spoofed message arrived"
# What the shell of main was told.
assert any("dropped by a route of agents.events" in t and "send-exit=" in t
           for t in texts), texts
PY
pass
