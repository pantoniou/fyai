#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify display/terminal_host=tmux for a terminal session of the model: the
# session opens a pane of tmux beside it that runs `session terminal`, and
# the pane does not take the focus; `/zoom NAME` focuses it. The output of
# the program shows in the pane, its keys reach the program, and a close of
# the pane (a SIGHUP of its program) ends the session of the model. The
# transcript of the session does not show in the pane. A fake `tmux` on PATH
# records each command and runs the program of a pane in the background, with
# its input from a FIFO and its output in a file; it says on FIFOs, which it
# opens for reading and writing so that a write never waits, when a pane
# opened and when its program ended.
set -eu
. "$(dirname "$0")/../harness.sh"

# The follow-up request comes from the input wait of the program, which only
# Linux reports. See fyai_process_reads_stdin().
[ "$(uname -s)" = "Linux" ] || skip "an input wait is reported on Linux only"

fyai_test_setup
mock_start terminal_host_shell.json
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
		echo \$n 1<>"$SYNC/ended"
	) </dev/null >/dev/null 2>&1 &
	echo "%\$n" ;;
esac
exit 0
EOF
chmod +x "$TEST_DIR/bin/tmux"

DONE="$SYNC/done"
PATH="$TEST_DIR/bin:$PATH" TMUX=/tmp/fake,1,0 TMUX_PANE=%0 \
	pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 40
steps:
  - type: "open a terminal"
  - wait-screen: "watch runs in tmux pane %1"
    timeout: session
  - type: "/zoom watch"
  - wait-screen: "zoom: tmux pane %1 of watch"
    timeout: session
  - wait-file: "$TEST_DIR/panes/1.out"
    contains: got-from-the-pane
    timeout: session
  - wait-screen: "The pane typed into it."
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

# sync_seen: wait until the driver writes its checkpoint to the FIFO of fd
# 9, for at most 30 seconds. The case holds that FIFO open, so the open of
# the driver does not wait, and the rest of the screen stays in the FIFO.
sync_seen() {
	local line

	read -r -t 30 -u 9 line || true
}

# The program shows in the pane, and a line typed in the pane reaches it.
[ "$(sync_read 7)" = 1 ] || fail "no pane opened: $(cat "$TMUX_LOG")"
printf 'from-the-pane\n' >"$TEST_DIR/panes/1.in"
sync_seen
grep -qF "term-screen-row" "$TEST_DIR/panes/1.out" &&
	grep -qF "got-from-the-pane" "$TEST_DIR/panes/1.out" ||
	fail "the pane did not show the program: $(cat "$TEST_DIR/panes/1.out")"

# The pane shows the program alone: the transcript of the session, which
# went on while the pane was open, stays out of it.
grep -aqE "The session runs|The pane typed into it|is waiting for input" "$TEST_DIR/panes/1.out" &&
	fail "the pane showed the transcript: $(cat -v "$TEST_DIR/panes/1.out")"

# A close of the pane (its hangup) ends the attach, and with it the program.
kill -HUP "$(cat "$TEST_DIR/panes/1.pid")"
[ "$(sync_read 8)" = 1 ] || fail "the attach did not end on a hangup"

grep -qE "^split-window -h -d -P -F #\{pane_id\} -t %0 -c $TEST_DIR .*fyai -b main session terminal watch\$" "$TMUX_LOG" ||
	fail "tmux did not split the pane of the session without focus: $(cat "$TMUX_LOG")"
grep -qF "select-pane -t %1 -T fyai watch" "$TMUX_LOG" ||
	fail "the pane has no title: $(cat "$TMUX_LOG")"
grep -qx "select-pane -t %1" "$TMUX_LOG" ||
	fail "/zoom did not focus the pane: $(cat "$TMUX_LOG")"
echo ok >"$DONE"
wait "$driver" || fail "the session failed: $(tail -c 3000 "$TEST_DIR/main.out")"
pass
