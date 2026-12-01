#!/bin/bash
# SPDX-License-Identifier: MIT
# A route that sends events to a conversation: the rule is checked when the
# server is configured, and a process that has no project server to take the
# conversation wakes the session with the event.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_events.json
EVENTS_LOG="$TEST_DIR/mcp-events.jsonl"

server() {
	printf "mcp/servers/src={transport: stdio, command: '%s', args: ['%s/mock/mock_mcp_events.py'], env: {MCP_EVENTS_LOG: '%s'}, cwd: '%s', events: true, route: %s}" \
	       "$PYTHON" "$TESTS_DIR" "$EVENTS_LOG" "$TEST_DIR" "$1"
}

# A rule that names another action, a template that is no branch name, an
# unknown key, and both a `do` and a `decide` fail when the server starts.
for route in "[{do: {wake: other}}]" \
	     "[{do: {wake: branch-per-conversation, from: 'no spaces'}}]" \
	     "[{do: {wake: branch-per-conversation, extra: 1}}]"; do
	run_fyai --set api=chat-completions --set mcp/enabled=true \
		 --set "$(server "$route")" \
		 --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model hello
	cat "$TEST_DIR/stdout" "$TEST_DIR/stderr" > "$TEST_DIR/out"
	grep -qF "a rule sends to conversations" "$TEST_DIR/out" ||
		fail "no complaint about the rule $route"
done
run_fyai --set api=chat-completions --set mcp/enabled=true \
	 --set "$(server '[{do: {wake: branch-per-conversation}, decide: triage}]')" \
	 --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model hello
cat "$TEST_DIR/stdout" "$TEST_DIR/stderr" > "$TEST_DIR/out"
grep -qF "a rule does drop or wake" "$TEST_DIR/out" ||
	fail "a rule with a do and a decide was accepted"

# The runs above sent their prompt to the mock, which plays its scenario in
# order: start it again for the session.
mock_start mcp_events.json

# The kind names its conversation, and nothing here takes it: the event wakes
# the session, as a plain wake does.
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --set mcp/enabled=true \
    --set "$(server '[{do: {wake: branch-per-conversation, from: template}}]')" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: use src echo
  - wait: Events seen.
    timeout: session
  - type: /exit
PTY

"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the event did not wake the session"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[1]["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert "[event 'src/message'] C0123/1.1" in text, text
PY

mock_stop 2
pass
