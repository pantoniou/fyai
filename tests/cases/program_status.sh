#!/bin/bash
# SPDX-License-Identifier: MIT
# The session tells its terminal what it does with OSC 7501: working while a
# turn runs, what the model says with the program_status tool, idle when the
# turn ends, and a clear when the user leaves. A report is sent once: the same
# status is not sent twice in a row. display/program_status=title writes the
# window title instead, and off writes nothing.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

"$PYTHON" -I - "$TEST_DIR/scenario.json" <<'PY'
import json
import sys


def delta(d, finish=None):
    return {"choices": [{"index": 0, "delta": d, "finish_reason": finish}]}


status = {"state": "working", "message": "Checking the notes", "progress": 40}
first = [delta({"role": "assistant"}), delta({"tool_calls": [{
    "index": 0, "id": "call_0", "type": "function",
    "function": {"name": "program_status",
                 "arguments": json.dumps(status)}}]}),
    delta({}, "tool_calls")]
second = [delta({"role": "assistant"}), delta({"content": "Done."}),
          delta({}, "stop")]
json.dump({"steps": [{"done": True, "sse": first},
                     {"done": True, "sse": second}]},
          open(sys.argv[1], "w"))
PY

cat > "$TEST_DIR/script" <<'PTY'
steps:
  - type: go on
  - wait: Done.
    timeout: session
PTY

# session NAME [ARGS]: one turn, then the driver's /exit.
session() {
	local name="$1"

	shift
	mock_start "$TEST_DIR/scenario.json"
	env -u FYAI_TRACE -u FYAI_TRACE_LEVEL "$FYAI_BIN" __pty-driver \
		"$TEST_DIR/script" "$TEST_DIR/$name.out" \
		"$FYAI_BIN" -k test-key --theme dark \
		--set display/markdown=true --set display/stream=true \
		--set display/screen=primary --set tools=true \
		--set api=chat-completions \
		--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i "$@"
	mock_stop 2
}

# reports FILE: the OSC 7501 reports of FILE, one decoded line each.
reports() {
	"$PYTHON" -I - "$1" <<'PY'
import base64, re, sys

data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
for body in re.findall(r"\x1b\]7501;([^\x1b\x07]*)(?:\x1b\\|\x07)", data):
    kv = dict(p.split("=", 1) for p in body.split(":") if "=" in p)
    if not kv:
        continue
    if "msg" in kv:
        kv["msg"] = base64.b64decode(kv["msg"]).decode()
    print(" ".join(f"{k}={v}" for k, v in kv.items()))
PY
}

session osc --set display/program_status=osc || fail "the session failed"
reports "$TEST_DIR/osc.out" > "$TEST_DIR/osc.rep"
grep -q "^state=working app=fyai progress=40 msg=Checking the notes$" \
	"$TEST_DIR/osc.rep" || fail "the status of the model was not reported: $(cat "$TEST_DIR/osc.rep")"
grep -q "^state=idle app=fyai$" "$TEST_DIR/osc.rep" ||
	fail "the end of the turn did not report idle: $(cat "$TEST_DIR/osc.rep")"
[ "$(tail -n 1 "$TEST_DIR/osc.rep")" = "state=clear" ] ||
	fail "leaving did not clear the record: $(cat "$TEST_DIR/osc.rep")"
[ -z "$(uniq -d "$TEST_DIR/osc.rep")" ] ||
	fail "a report was sent twice in a row: $(cat "$TEST_DIR/osc.rep")"
! grep -a -q $'\033]2;fyai:' "$TEST_DIR/osc.out" || fail "osc mode set the title"

session title --set display/program_status=title ||
	fail "the session with the title failed"
grep -a -q $'\033]2;fyai: working - Checking the notes\033\\\\' \
	"$TEST_DIR/title.out" || fail "the title did not carry the status"
! grep -a -q $'\033]7501;state=' "$TEST_DIR/title.out" || fail "title mode sent OSC 7501"

# The terminal of the driver answers DA1 and not the 7501 query: auto falls
# back to the title.
session auto || fail "the session with auto failed"
grep -a -q $'\033]2;fyai: working - Checking the notes\033\\\\' \
	"$TEST_DIR/auto.out" || fail "auto did not fall back to the title"
! grep -a -q $'\033]7501;state=' "$TEST_DIR/auto.out" || fail "auto sent OSC 7501 to a terminal without it"

session off --set display/program_status=off || fail "the session with it off failed"
! grep -a -q $'\033]7501;state=' "$TEST_DIR/off.out" || fail "off sent OSC 7501"
! grep -a -q $'\033]2;fyai:' "$TEST_DIR/off.out" || fail "off set the title"

pass
