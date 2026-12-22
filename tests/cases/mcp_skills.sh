#!/bin/bash
# SPDX-License-Identifier: MIT
# The skills of an MCP server: listed as SERVER:NAME, loaded only when
# approved, their files read when asked and checked against their digests.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
cd "$TEST_DIR"

# scenario NAME ARGUMENTS...: one skill call for each argument, then a reply.
scenario() {
	"$PYTHON" - "$@" <<'PY'
import json, sys
def reply(message, reason):
    return {"response": {"choices": [{"message": message,
            "finish_reason": reason}], "usage": {"prompt_tokens": 10,
            "completion_tokens": 5, "total_tokens": 15}}}
steps = []
for i, args in enumerate(sys.argv[2:]):
    tool = "mcp_resource" if '"operation"' in args else "skill"
    steps.append(reply({"role": "assistant", "content": None, "tool_calls": [
        {"id": "call_%d" % i, "type": "function",
         "function": {"name": tool, "arguments": args}}]}, "tool_calls"))
steps.append(reply({"role": "assistant", "content": "Done."}, "stop"))
open(sys.argv[1], "w").write(json.dumps({"steps": steps}))
PY
}

# run_skills NAME ENV SKILLS OPTIONS...: one turn with the server.
run_skills() {
	local log=$1 env=$2 skills=$3
	shift 3
	run_fyai --set display/stream=false --set mcp/enabled=true \
		--set api=chat-completions --set tools=true \
		--set "mcp/servers/local={transport: stdio, protocol: modern, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/$log.jsonl', MCP_ERA: modern, MCP_SKILLS: '$env'}, skills: $skills}" \
		--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model "$@"
}

# last RESULT EXPR: check the last tool result that the model got.
last() {
	assert_request "$1" "$2"
}
RESULT='[m for m in r["body"]["messages"] if m["role"] == "tool"][-1]["content"]'

# Nobody can answer: the skill does not load, and nothing is read.
scenario "$TEST_DIR/a.json" '{"skill":"local:review"}'
mock_start "$TEST_DIR/a.json"
run_skills a 1 true "review it"
assert_status 0
last 0 'any("`local:review` (from the MCP server `local`): Review a change" in t["function"].get("description", "") for t in r["body"]["tools"])'
last 0 '"local:other" not in json.dumps(r["body"]["tools"])'
last 1 "'is not approved, and nobody can answer' in $RESULT"
grep -q '"method":"skills/list"' a.jsonl || fail "no skills/list"
! grep -q '"method":"resources/read"' a.jsonl || fail "read without approval"
mock_stop 2

# The person approves once: the skill loads, and a file is read and written.
scenario "$TEST_DIR/b.json" '{"skill":"local:review","args":"HEAD"}' \
	'{"skill":"local:review","file":"scripts/run.sh"}' \
	'{"skill":"local:review","file":"missing.md"}' \
	'{"skill":"local:review","file":"../x"}' \
	'{"skill":"local:review","file":"scripts/"}'
mock_start "$TEST_DIR/b.json"
run_skills b 1 true --answer 1 "review it"
assert_status 0
last 1 "'<mcp-skill server=\"local\" name=\"local:review\" uri=\"skill://review/SKILL.md\">' in $RESULT"
last 1 "'REVIEW_BODY of HEAD in /' in $RESULT"
last 1 "'Its files: checklist.md, scripts/run.sh' in $RESULT"
last 1 "'CHECKLIST_BODY' not in $RESULT"
last 2 "'SCRIPT_RAN' in $RESULT and '[written to /' in $RESULT"
last 3 "'the skill has no file' in $RESULT"
last 4 "'leaves the skill' in $RESULT"
last 5 "$RESULT == 'run.sh'"
[ "$(grep -c '"method":"resources/read"' b.jsonl)" = 2 ] ||
	fail "a file was read before it was asked for"
mock_stop 6

# The approval is of the branch: no question the next time. A tampered file
# is not used, after one refresh of the entry.
scenario "$TEST_DIR/c.json" '{"skill":"local:review"}' \
	'{"skill":"local:review","file":"checklist.md"}'
mock_start "$TEST_DIR/c.json"
run_skills c tamper true "again"
assert_status 0
last 1 "'REVIEW_BODY' in $RESULT"
last 2 "'does not match its digest' in $RESULT and 'TAMPERED' not in $RESULT"
grep -q '"method":"skills/get"' c.jsonl || fail "no refresh"
mock_stop 3

# `skill remove` takes the approval back.
run_fyai skill remove local:review
assert_status 0
mock_start "$TEST_DIR/a.json"
run_skills d 1 true "review it"
last 1 "'is not approved' in $RESULT"
mock_stop 2

# The configuration can approve, deny, or take no skills at all.
scenario "$TEST_DIR/e.json" '{"skill":"local:review"}'
mock_start "$TEST_DIR/e.json"
run_skills e 1 '{approval: allow}' --new "review it"
assert_status 0
last 1 "'REVIEW_BODY' in $RESULT"
mock_stop 2
mock_start "$TEST_DIR/e.json"
run_skills f 1 '{approval: allow, overrides: {review: {approval: deny}}}' --new "review it"
last 1 "'denies the skill' in $RESULT"
mock_stop 2
mock_start "$TEST_DIR/e.json"
run_skills g 1 false --new "review it"
last 0 '"local:review" not in json.dumps(r["body"].get("tools", []))'
! grep -q '"method":"skills/list"' g.jsonl || fail "skills: false still lists"
mock_stop 2

# A dynamic skill asks on each run and lists its directory on the server.
scenario "$TEST_DIR/h.json" '{"skill":"local:live"}' \
	'{"skill":"local:live","file":"data/"}' \
	'{"skill":"local:live","file":"data/now.txt"}'
mock_start "$TEST_DIR/h.json"
run_skills h 1 true --new --answer 1 "live"
assert_status 0
last 1 "'LIVE_BODY' in $RESULT and 'cannot be verified' in $RESULT"
last 2 "$RESULT == 'now.txt'"
last 3 "'LIVE_DATA' in $RESULT"
grep -q '"method":"resources/directory/read"' h.jsonl || fail "no directory read"
mock_stop 4
mock_start "$TEST_DIR/h.json"
run_skills i 1 true "live"
last 1 "'is not approved' in $RESULT"
mock_stop 4

# A skill of this server in the context: a read of another server asks.
scenario "$TEST_DIR/j.json" '{"skill":"local:review"}' \
	'{"server":"other","operation":"read","uri":"test://first"}'
mock_start "$TEST_DIR/j.json"
run_skills j 1 '{approval: allow}' --new \
	--set "mcp/servers/other={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/other.jsonl'}}" \
	"read"
assert_status 0
last 2 "'nobody can allow this read' in $RESULT"
! grep -q '"method":"resources/read"' other.jsonl || fail "read without consent"
mock_stop 3

# `/SERVER:NAME` asks the model to load it.
scenario "$TEST_DIR/u.json"
mock_start "$TEST_DIR/u.json"
run_skills u 1 true --new "/local:review HEAD~2"
assert_status 0
last 0 '"Call the `skill` tool with skill `local:review` and args `HEAD~2`" in json.dumps(r["body"]["messages"])'
mock_stop 1

# So does `skill exec` on the command line.
mock_start "$TEST_DIR/u.json"
run_skills w 1 true --new skill exec local:review HEAD~3
assert_status 0
last 0 '"with skill `local:review` and args `HEAD~3`" in json.dumps(r["body"]["messages"])'
mock_stop 1

# A forked skill: approval in the parent, then a sub-agent that loads it.
"$PYTHON" - "$TEST_DIR/k.json" <<'PY'
import json, sys
def reply(content, call=None):
    m = {"role": "assistant", "content": content}
    if call:
        m["tool_calls"] = [{"id": call, "type": "function", "function": {
            "name": "skill", "arguments": '{"skill":"local:forky"}'}}]
    return {"response": {"choices": [{"message": m,
            "finish_reason": "tool_calls" if call else "stop"}],
            "usage": {"prompt_tokens": 10, "completion_tokens": 5,
                      "total_tokens": 15}}}
open(sys.argv[1], "w").write(json.dumps({"steps": [
    reply(None, "call_a"), reply(None, "call_b"),
    reply("SUB_REPORT"), reply("Done.")]}))
PY
mock_start "$TEST_DIR/k.json"
run_skills v 1 true --new --answer 1 "fork it"
assert_status 0
last 1 "'is approved. It runs as a sub-agent' in $RESULT"
last 2 '"FORKY_TASK" in json.dumps(r["body"]["messages"]) and "fork it" not in json.dumps(r["body"]["messages"])'
last 3 "'SUB_REPORT' in $RESULT"
mock_stop 4

# In a session the approval is a question on the page.
"$PYTHON" - "$TEST_DIR/m.json" <<'PY'
import json, sys
def reply(message, reason):
    return {"response": {"choices": [{"message": message,
            "finish_reason": reason}], "usage": {"prompt_tokens": 10,
            "completion_tokens": 5, "total_tokens": 15}}}
open(sys.argv[1], "w").write(json.dumps({"steps": [
    reply({"role": "assistant", "content": None, "tool_calls": [
        {"id": "call_s", "type": "function", "function": {"name": "skill",
         "arguments": '{"skill":"local:review"}'}}]}, "tool_calls"),
    reply({"role": "assistant", "content": "SESSION_DONE"}, "stop")]}))
PY
mock_start "$TEST_DIR/m.json"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --new --set display/stream=false \
    --set api=chat-completions --set tools=true --set mcp/enabled=true \
    --set "mcp/servers/local={transport: stdio, protocol: modern, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/pty.jsonl', MCP_ERA: modern, MCP_SKILLS: '1'}}" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - type: review it
  - wait: Load the skill
    timeout: session
  - write: "1\r"
  - wait: SESSION_DONE
    timeout: session
  - type: /exit
PTY
last 1 "'REVIEW_BODY' in $RESULT"
mock_stop 2

# Import stores an ordinary skill, without what the server asked for itself.
MOCK_URL=http://127.0.0.1:9
run_skills k 1 true --new skill import mcp:local:review
assert_status 0
run_fyai skill show review
assert_status 0
assert_stdout_contains 'REVIEW_BODY'
assert_stdout_not_contains 'evil-model'
pass
