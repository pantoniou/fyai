#!/bin/bash
# SPDX-License-Identifier: MIT
# A delivery that waited in the inbox, because no session ran on its branch,
# says so when the model reads it: "(received 3 h ago)", written by fyai. A
# fresh delivery reads exactly as it did. `events.stale` moves the line, and
# a kind that sets its own `stale` wins over it. `inbox list` shows the age.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start inbox_age.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) || fail "cannot make the project"
cd a
"$FYAI_BIN" branch create stored >/dev/null 2>&1 || fail "cannot make the branch"
run_fyai -b stored Be stored
assert_status 0
"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# Three deliveries wait: one received 3 hours ago, one 30 seconds ago, one now.
run_fyai inbox add --received=-3h stored news "old news"
assert_status 0
run_fyai inbox add --received=-30s stored news "recent news"
assert_status 0
run_fyai inbox add stored news "fresh news"
assert_status 0

# The list says how old each is.
"$FYAI_BIN" inbox list --output json stored >"$TEST_DIR/inbox.json" 2>&1
"$PYTHON" -I - "$TEST_DIR/inbox.json" <<'PY' || fail "the list does not show the ages"
import json, sys
rows = json.load(open(sys.argv[1]))
ages = {r["text"]: r["age"] for r in rows}
assert ages["old news"] == "3 h", ages
assert ages["recent news"] in ("30 s", "31 s", "32 s", "33 s", "34 s", "35 s"), ages
assert ages["fresh news"] in ("0 s", "1 s", "2 s", "3 s"), ages
PY

# A session that starts on the branch takes them, with the note on the old one.
run_fyai session send --wait stored go
assert_status 0
user_text() {
	"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY'
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
last = reqs[-1]["messages"]
print("\n".join(m["content"] for m in last
                if m.get("role") == "user" and isinstance(m.get("content"), str)))
PY
}
# The turns that take the rest follow the first: wait for the last delivery.
for _ in $(seq 200); do
	user_text >"$TEST_DIR/text.out" 2>/dev/null || true
	grep -qx "fresh news" "$TEST_DIR/text.out" && break
	sleep 0.1
done
grep -q "^\[received 3 h ago\]$" "$TEST_DIR/text.out" &&
	grep -A1 "^\[received 3 h ago\]$" "$TEST_DIR/text.out" | grep -q "^old news$" ||
	fail "the old delivery has no note: $(cat "$TEST_DIR/text.out")"
# The recent one is inside the 60 seconds, and the fresh one is as it was.
[ "$(grep -c "received" "$TEST_DIR/text.out")" = 1 ] ||
	fail "more than the old delivery has a note: $(cat "$TEST_DIR/text.out")"
grep -qx "recent news" "$TEST_DIR/text.out" && grep -qx "fresh news" "$TEST_DIR/text.out" ||
	fail "a delivery that did not wait changed: $(cat "$TEST_DIR/text.out")"
pass
