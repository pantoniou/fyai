#!/bin/bash
# SPDX-License-Identifier: MIT
# `fyai serve stop` returns when the server is gone: its socket removed and
# its workers ended, so nothing writes into the project after the command
# returns. Before, it returned at the answer of the server, which stopped its
# workers afterwards, and a case that removed its directory at once lost a race
# with the log and the files of that stop.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_idle.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) ||
	fail "cannot make the project"
cd a
# A round that fails must not leave its server.
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# alive PID: true while the process runs; a zombie that nothing reaped is gone.
alive() {
	local stat
	stat=$(ps -o stat= -p "$1" 2>/dev/null | tr -d ' ') || return 1
	[ -n "$stat" ] && [ "${stat#Z}" = "$stat" ]
}

for i in 1 2 3; do
	"$FYAI_BIN" -b main serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
		fail "round $i: the server did not start: $(cat "$TEST_DIR/serve.out")"
	status=$("$FYAI_BIN" serve status) || fail "round $i: no status"
	server=$(printf '%s\n' "$status" | sed -n 's/^pid: //p')
	worker=$(printf '%s\n' "$status" | sed -n 's/^- pid: //p' | head -1)
	[ -n "$server" ] && [ -n "$worker" ] ||
		fail "round $i: no pids in: $status"
	sock=.fyai/unix/remote.sock
	"$FYAI_BIN" serve stop >/dev/null 2>&1 || fail "round $i: serve stop failed"
	# At once, with no wait of the test: the stop has finished.
	[ ! -e "$sock" ] || fail "round $i: the socket is still there"
	! alive "$server" || fail "round $i: the server $server still runs"
	! alive "$worker" || fail "round $i: the worker $worker still runs"
done

# A source of the root session that is slow to end: half a second goes between
# the signal that asks it to end and its end. The stop returns after it, and
# nothing of the server is left.
mark="FYAI_STOP_MARK_$$"
cat >"$TEST_DIR/slow.yaml" <<YAML
mcp:
  enabled: true
  servers:
    slow:
      transport: stdio
      command: /bin/sh
      args: ['-c', 'trap "sleep 0.5; exit 0" TERM HUP; while :; do sleep 0.1; done', '$mark']
YAML
"$FYAI_BIN" --config "$TEST_DIR/slow.yaml" -b main serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server with a slow source did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit 'pkill -KILL -f "'"$mark"'" 2>/dev/null || true'
status=$("$FYAI_BIN" serve status) || fail "no status"
server=$(printf '%s\n' "$status" | sed -n 's/^pid: //p')
# The source starts with the root session; wait for it.
for _ in $(seq 1 100); do
	pgrep -f "$mark" >/dev/null && break
	sleep 0.1
done
pgrep -f "$mark" >/dev/null || fail "the slow source did not start"
"$FYAI_BIN" serve stop >/dev/null 2>&1 || fail "serve stop failed"
! alive "$server" || fail "the server $server still runs after the stop"
! pgrep -f "$mark" >/dev/null || fail "the slow source still runs after the stop"
echo "PASS: serve_stop_waits"
