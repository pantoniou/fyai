#!/bin/bash
# SPDX-License-Identifier: MIT
# A session that jumps to a member runs under the configuration of the
# member's branch, and the one that jumped keeps its own: the temperature of
# each branch is in the requests of the turns that ran there, and a --set of
# the root session is not the member's.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_jump.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
# The root session is the main branch of this project, the member is in a.
"$FYAI_BIN" -b main config set temperature 0.77 >/dev/null 2>&1 ||
	fail "cannot set the temperature of the root session"
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create fleet/work >/dev/null 2>&1 &&
	"$FYAI_BIN" -b fleet/work config set temperature 0.33 >/dev/null 2>&1) ||
	fail "cannot make the project"
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the root server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'
mock_watch
run_fyai fleet start --branch fleet/work a Do the work
assert_status 0
wait_requests 1

pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -b main -i 8<&- <<'PTY'
steps:
  - type: Say done
  - wait-screen: "All done."
    timeout: session
  - type: /jump a:fleet/work
  - wait-screen: "Work done."
    timeout: session
  - wait-screen: "jumped from .:main"
    timeout: session
  - type: Member line
  - wait-screen: "Member reply."
    timeout: session
  - type: /root
  - wait-screen: "All done."
    timeout: session
  - type: Root again
  - wait-screen: "Root reply."
    timeout: session
  - type: /jump a
  - wait-screen: "jumped from .:main"
    timeout: session
PTY
"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the turns ran in the wrong sessions"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
def users(r):
    return [m["content"] for m in r["body"]["messages"] if m["role"] == "user"]
member = [r for r in reqs if "Member line" in users(r)]
root = [r for r in reqs if "Root again" in users(r)]
assert len(member) == 1 and users(member[0]) == ["Do the work", "Member line"], users(member[0])
assert len(root) == 1 and users(root[0]) == ["Say done", "Root again"], users(root[0])
assert member[0]["body"]["temperature"] == 0.33, member[0]["body"].get("temperature")
assert root[0]["body"]["temperature"] == 0.77, root[0]["body"].get("temperature")
PY
pass
