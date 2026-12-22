#!/bin/bash
# SPDX-License-Identifier: MIT
# A Claude Code channel server: with `channel` in its entry, its messages are
# events of the kind `channel`, framed as data; fyai speaks the legacy
# protocol to it and takes no part in the permission relay. Without
# `channel` it is a tool server.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
cd "$TEST_DIR"

# run_channel NAME CHANNEL COUNT EXTRA: a session that calls echo once, then
# does STEPS.
STEPS=''
run_channel() {
	local log=$1 channel=$2 count=$3 extra=$4
	pty_run "$TEST_DIR/$log.pty" \
	    "$FYAI_BIN" -k test-key --new --set display/stream=false \
	    --set api=chat-completions --set mcp/enabled=true \
	    --set "mcp/servers/chat={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_channel.py'], env: {MCP_CHANNEL_LOG: '$TEST_DIR/$log.jsonl', MCP_CHANNEL_COUNT: '$count'}, cwd: '$TEST_DIR'$channel$extra}" \
	    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<PTY
timeout: 30
steps:
  - type: use chat echo
  - wait: Events seen.
    timeout: session
$STEPS
  - type: /exit
PTY
}

# The text of the user messages of the last request, to $1.
users() {
	"$PYTHON" - "$TEST_DIR/requests.jsonl" >"$1" <<'PY'
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
print("\n".join(m["content"] for m in reqs[-1]["body"]["messages"]
                if m.get("role") in ("user", "system") and
                isinstance(m.get("content"), str)))
PY
}

scenario() {
	"$PYTHON" - "$TEST_DIR/channel.json" "$@" <<'PY'
import json, sys
def reply(message, reason):
    return {"response": {"choices": [{"message": message,
            "finish_reason": reason}], "usage": {"prompt_tokens": 10,
            "completion_tokens": 5, "total_tokens": 15}}}
steps = []
for i, call in enumerate(sys.argv[2:]):
    name, args = call.split(" ", 1)
    steps.append(reply({"role": "assistant", "content": None, "tool_calls": [
        {"id": "call_%d" % i, "type": "function",
         "function": {"name": name, "arguments": args}}]}, "tool_calls"))
steps.append(reply({"role": "assistant", "content": "Events seen."}, "stop"))
open(sys.argv[1], "w").write(json.dumps({"steps": steps}))
PY
}

# The message reaches the model as data of an unknown sender.
scenario 'mcp__chat__echo {}'
mock_start "$TEST_DIR/channel.json"
run_channel a ', channel: true' 1 ''
users a.txt
grep -q "\[event 'chat/channel'\] ch-" a.txt || fail "no channel event"
grep -q '<external-data source="chat" kind="channel"' a.txt || fail "no frame"
grep -q 'CHAT_1 <\\/external-data>' a.txt || fail "the frame can be closed"
grep -q '"chat_id": *"C7"' a.txt || fail "no meta"
! grep -q DROPPED a.txt || fail "a key that is no identifier was kept"
grep -q 'trust: anyone' a.txt || fail "the sender is trusted"
grep -q 'as an event `chat/channel`' requests.jsonl || fail "no note on the tag"
grep -q '"method": "initialize"' a.jsonl || fail "no initialize"
! grep -q 'server/discover\|events/list\|permission' a.jsonl ||
	fail "a request that a channel does not get"
mock_stop 2

# The configuration names the sender; the owner is trusted. A bound action
# answers the chat of the message.
scenario 'mcp__chat__echo {}' 'mcp__chat__reply {"text":"hi"}'
mock_start "$TEST_DIR/channel.json"
run_channel b ', channel: {principal: /meta/user_id, actions: {reply: {bind: {chat_id: /meta/chat_id}}}}' 1 ', principals: {"12345": owner}'
users b.txt
grep -q 'from 12345 (owner)' b.txt || fail "no principal"
! grep -q 'not the owner' b.txt || fail "the owner is not trusted"
grep -q '"name": "reply".*"chat_id": "C7"' b.jsonl ||
	grep -q '"arguments": {[^}]*"chat_id": "C7"' b.jsonl ||
	fail "the reply did not go to the chat of the message"
mock_stop 3

# A message cannot be sent again: those that find the window full wait, and
# each reaches a later turn, in order.
scenario 'mcp__chat__echo {}'
"$PYTHON" - "$TEST_DIR/channel.json" <<'PY'
import json, sys
v = json.load(open(sys.argv[1]))
v["steps"] += [v["steps"][-1]] * 8
json.dump(v, open(sys.argv[1], "w"))
PY
mock_start "$TEST_DIR/channel.json"
STEPS="  - wait: CHAT_6
    timeout: session"
run_channel c ', channel: true' 6 ', event_window: 2'
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "messages were lost"
import json, re, sys
seen = []
for line in open(sys.argv[1]):
    for m in json.loads(line)["body"]["messages"]:
        if m.get("role") == "user" and isinstance(m.get("content"), str):
            seen += [int(n) for n in re.findall(r"CHAT_(\d+) ", m["content"])
                     if int(n) not in seen]
assert seen == [1, 2, 3, 4, 5, 6], seen
PY

# Without `channel` the server is a tool server, and status says so.
scenario 'mcp__chat__echo {}'
mock_start "$TEST_DIR/channel.json"
STEPS="  - type: /mcp status
  - wait: not enabled
    timeout: session"
run_channel d '' 1 ''
users d.txt
! grep -q CHAT_1 d.txt || fail "a channel that was not enabled"
mock_stop 2

pass
