#!/bin/bash
# SPDX-License-Identifier: MIT
# The transcript draws the note of a delivery that waited in the header of its
# card, "(received 3 h ago)", and the text that the model reads has it on the
# first line, outside the frame of the data.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start inbox_age.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}' --set display/markdown=true)
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
run_fyai inbox add --received=-3h stored news $'[message \'peer\']\nhello from the past'
assert_status 0

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -b stored -i "${set_common[@]}" <<'PTY'
timeout: 30
steps:
  - wait: hello from the past
    timeout: session
  - type: /exit
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TEST_DIR/requests.jsonl" <<'PY' || fail "the card or the text has no note of the age"
import json, re, sys
raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()
text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", raw)
# The card: the header says it, the body is the message.
assert re.search(r"message\s+peer\s+\(received 3 h ago\)", text), text
assert "hello from the past" in text, text
# The model: the note ends the first line, the message follows.
reqs = [json.loads(l)["body"] for l in open(sys.argv[2])]
msgs = [m["content"] for r in reqs for m in r["messages"]
        if m.get("role") == "user" and isinstance(m.get("content"), str)]
assert "[message 'peer'] (received 3 h ago)\nhello from the past" in msgs, msgs
PY
pass
