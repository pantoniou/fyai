#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify display/terminal_host=tmux: a bang command of a session in tmux opens
# a pane of tmux beside the session that runs `session terminal`, its keys
# reach the program and its output shows in the pane, and a close of the pane
# (a SIGHUP of its program) ends the command. A fake `tmux` on PATH records
# each command and runs the program of a pane in the background, with its
# input from a FIFO and its output in a file; it says on FIFOs when a pane
# opened and when its program ended. It opens those FIFOs for reading and
# writing, so that a write never waits for a reader, and the case reads them
# with a time limit and stops the programs of the panes when it ends.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_supervise.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set 'api_key={type: env, value: MOCK_KEY}' \
    --set display/terminal_host=tmux >/dev/null 2>&1

SYNC="$HOME/sync"
mkdir -p "$TEST_DIR/bin" "$TEST_DIR/panes" "$SYNC"
mkfifo "$SYNC/opened" "$SYNC/ended" "$SYNC/seen"
# The case holds the FIFOs open for its whole run: a FIFO that no process
# holds open drops what a process wrote to it, and the case would lose the
# line of a pane that opens before the case reads.
exec 7<>"$SYNC/opened" 8<>"$SYNC/ended" 9<>"$SYNC/seen"
TMUX_LOG="$TEST_DIR/tmux.log"
: >"$TMUX_LOG"

stop_panes() {
	local pid
	for pid in "$TEST_DIR"/panes/*.pid; do
		[ -f "$pid" ] && kill -KILL "$(cat "$pid")" 2>/dev/null || true
	done
}
fyai_test_on_exit stop_panes
cat >"$TEST_DIR/bin/tmux" <<EOF
#!/bin/bash
echo "\$*" >>"$TMUX_LOG"
case "\$1" in
-V) echo "tmux 3.4" ;;
split-window)
	shift
	while [ \$# -gt 0 ]; do
		case "\$1" in
		-h|-v|-d|-P) shift ;;
		-F|-t|-c) shift 2 ;;
		*) break ;;
		esac
	done
	n=\$(ls "$TEST_DIR/panes" | grep -c '\.in\$' || true)
	n=\$((n + 1))
	mkfifo "$TEST_DIR/panes/\$n.in"
	(
		"\$@" <>"$TEST_DIR/panes/\$n.in" >"$TEST_DIR/panes/\$n.out" 2>&1 &
		echo \$! >"$TEST_DIR/panes/\$n.pid"
		echo \$n 1<>"$SYNC/opened"
		wait \$!
		echo \$? >"$TEST_DIR/panes/\$n.status"
		echo \$n 1<>"$SYNC/ended"
	) </dev/null >/dev/null 2>&1 &
	echo "%\$n" ;;
esac
exit 0
EOF
chmod +x "$TEST_DIR/bin/tmux"

# A bang takes the lowest free name: when the session dropped the first
# before the second starts, the second is bang-1 too, else bang-2. Either
# opens a new pane.
DONE="$SYNC/done"
PATH="$TEST_DIR/bin:$PATH" TMUX=/tmp/fake,1,0 TMUX_PANE=%0 \
	pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 40
steps:
  - type: "!read line; echo got-\$line; exit 4"
  - wait-screen: "bang-1 runs in tmux pane %1"
    timeout: session
  - type: "!cat"
  - wait-screen: "runs in tmux pane %2"
    timeout: session
  - wait-file: "$TEST_DIR/panes/2.out"
    contains: ping
    timeout: session
  - checkpoint: "$SYNC/seen"
    timeout: session
  - wait-file: "$DONE"
    contains: ok
    timeout: session
PTY
driver=$!
fyai_test_on_exit "kill -KILL $driver 2>/dev/null"

# sync_read FD: the next number on the FIFO of FD, or nothing after 30
# seconds.
sync_read() {
	local n=""
	read -r -t 30 -u "$1" n || true
	echo "$n"
}

# The keys of the first pane reach the program, its output shows there, and
# its status is the status of the attach.
[ "$(sync_read 7)" = 1 ] || fail "no pane opened: $(cat "$TMUX_LOG")"
printf 'from-the-pane\n' >"$TEST_DIR/panes/1.in"
[ "$(sync_read 8)" = 1 ] || fail "the first pane did not end: $(cat "$TMUX_LOG")"
grep -qF "got-from-the-pane" "$TEST_DIR/panes/1.out" ||
	fail "the pane did not show the program: $(cat "$TEST_DIR/panes/1.out")"
[ "$(cat "$TEST_DIR/panes/1.status")" = 4 ] ||
	fail "the attach did not end with the program: $(cat "$TEST_DIR/panes/1.out")"

# sync_seen: wait until the driver writes its checkpoint to the FIFO of fd
# 9, for at most 30 seconds. The case holds that FIFO open, so the open of
# the driver does not wait, and the rest of the screen stays in the FIFO.
sync_seen() {
	local line

	read -r -t 30 -u 9 line || true
}

# A close of the second pane (its hangup) ends its attach, and with it cat,
# and the attach ends cleanly. The hangup comes when cat echoes a line typed
# in the pane: the attach found its terminal.
[ "$(sync_read 7)" = 2 ] || fail "no second pane: $(cat "$TMUX_LOG")"
printf 'ping\n' >"$TEST_DIR/panes/2.in"
sync_seen
kill -HUP "$(cat "$TEST_DIR/panes/2.pid")"
[ "$(sync_read 8)" = 2 ] || fail "the attach did not end on a hangup"
[ "$(cat "$TEST_DIR/panes/2.status")" = 0 ] ||
	fail "the attach did not close cat: $(cat "$TEST_DIR/panes/2.out")"

grep -qE "^split-window -h -P -F #\{pane_id\} -t %0 -c $TEST_DIR .*fyai -b main session terminal bang-1\$" "$TMUX_LOG" ||
	fail "tmux did not split the pane of the session: $(cat "$TMUX_LOG")"
[ "$(grep -c '^split-window ' "$TMUX_LOG")" = 2 ] || fail "not two panes: $(cat "$TMUX_LOG")"
grep -qF "select-pane -t %1 -T fyai bang-1" "$TMUX_LOG" &&
	grep -qE "^select-pane -t %2 -T fyai bang-[12]\$" "$TMUX_LOG" ||
	fail "the pane has no title: $(cat "$TMUX_LOG")"
echo ok >"$DONE"
wait "$driver" || fail "the session failed: $(tail -c 3000 "$TEST_DIR/main.out")"
pass
