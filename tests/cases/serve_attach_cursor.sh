#!/bin/bash
# SPDX-License-Identifier: MIT
# The cursor of an attached source is in the store, in the root of the branch
# of the owner (doc/event-durability-sdd.md, section 3.3). The owner is killed
# while the room of one event cannot publish it: the cursor that fyai holds
# afterwards is that of the event that was published, and no file keeps it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_attach_cursor.json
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
  local: {}
YAML
cd a
start_server() {
	"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
		fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
}
start_server
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

run_mode() {
	"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_source.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
		"$TEST_DIR/$1.log" "$FYAI_TIMEOUT_SCALE" "$1" >"$TEST_DIR/$1.out" 2>&1 ||
		fail "the generator ($1) did not finish: $(cat "$TEST_DIR/$1.out") $(cat "$TEST_DIR/$1.log" 2>/dev/null)"
}
cursors() {
	"$FYAI_BIN" inbox list --cursors --output json owner 2>/dev/null |
		"$PYTHON" -I -c 'import json,sys
for r in json.load(sys.stdin):
    print(r["source"], r["cursor"])' 2>/dev/null || true
}

run_mode kill1

# The root of the owner holds c1 once the turn of e1 is stored; e2 waits behind
# the turn of e1, whose model does not answer.
deadline=$((SECONDS + 30 * FYAI_TIMEOUT_SCALE))
until [ "$(cursors)" = "local c1" ]; do
	[ "$SECONDS" -lt "$deadline" ] ||
		fail "the root of the owner does not hold c1: '$(cursors)'"
	sleep 0.1
done
# The owner has not taken e2: it is accepted and waits; it is in no root.
sleep 1

# Kill the owner and everything of the server, without a word.
server=$(sed -n 's/^serve: started the server \([0-9]*\) .*/\1/p' "$TEST_DIR/serve.out")
[ -n "$server" ] || fail "no pid of the server in: $(cat "$TEST_DIR/serve.out")"
pkill -9 -P "$server" || true
kill -9 "$server"
sleep 0.5
rm -f "$TEST_DIR/a/.fyai/unix/remote.sock"

[ "$(cursors)" = "local c1" ] || fail "the cursor is not c1 after the kill: '$(cursors)'"
[ ! -e "$TEST_DIR/a/.fyai/sources" ] || fail "a file keeps the cursor: $(ls -R "$TEST_DIR/a/.fyai/sources")"

# A server that starts again: the attach answer says c1, the cursor of what
# was published, and e2 sent again is taken.
: >"$TEST_DIR/serve.out"
start_server
run_mode kill2
"$PYTHON" -I - "$TEST_DIR/kill2.log" <<'PY' || fail "the attach after the kill did not report c1"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
att = [r["attached"] for r in rows if "attached" in r][0]
assert att.get("cursor") == "c1", att
init = [r["initialize"] for r in rows if "initialize" in r][0]
assert init.get("cursor") == "c1", init
assert any(r.get("done") for r in rows), rows
PY
pass
