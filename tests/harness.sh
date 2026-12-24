# SPDX-License-Identifier: MIT
# harness.sh - shared plumbing for the fyai functional test cases.
#
# Every case script sources this file. Contract (set by CMake/add_test env or
# by the caller):
#   FYAI_BIN   - path to the fyai binary under test        (or argv[1])
#   FYAI_TEST_BIN - runs the cases against this binary instead of FYAI_BIN,
#                that is the one CMake names: a static or Fil-C build
#   PYTHON     - python3 interpreter                        (default python3)
#   TESTS_DIR  - the source tests/ directory                (or derived)
#
# Each case runs in its own scratch directory with HOME/XDG_* redirected into
# it, so nothing touches the real ~/.fyai, ~/.config or the network.

set -u

FYAI_BIN="${FYAI_TEST_BIN:-${FYAI_BIN:-${1:-}}}"
PYTHON="${PYTHON:-python3}"
TESTS_DIR="${TESTS_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
SCENARIOS_DIR="$TESTS_DIR/scenarios"
# A PTY script names these as ${NAME}.
export FYAI_BIN PYTHON TESTS_DIR
FYAI_VALGRIND="${FYAI_VALGRIND:-}"

[ -x "$FYAI_BIN" ] || { echo "harness: FYAI_BIN not set/executable" >&2; exit 99; }

MOCK_PID=""
TEST_DIR=""

# How much longer every wait in a case waits. A sanitized build, or a suite run
# with many jobs at once, takes several times as long for the same work: a case
# must wait that much longer rather than report a failure that says nothing
# about the code. CMake sets it for the sanitized tree; the PTY drivers read
# the same variable. An exported FYAI_TIMEOUT_SCALE wins over it, so one run
# can wait longer without reconfiguring.
FYAI_TIMEOUT_SCALE="${FYAI_TIMEOUT_SCALE:-${FYAI_TIMEOUT_SCALE_DEFAULT:-1}}"
case "$FYAI_TIMEOUT_SCALE" in
*[!0-9]*|"") FYAI_TIMEOUT_SCALE=1 ;;
0) FYAI_TIMEOUT_SCALE=1 ;;
esac
export FYAI_TIMEOUT_SCALE

# The libfypalette terminal probe ends when the terminal answers DA1. A slow
# runner answers late; if the time limit ends the probe first, the result is
# incomplete. A driver that answers ends the probe at once, so a long limit
# costs nothing.
export FYPAL_PROBE_TIMEOUT_MS="${FYPAL_PROBE_TIMEOUT_MS:-30000}"
# PTY scripts import the terminal replies from term_reply.py.
export PYTHONPATH="$TESTS_DIR${PYTHONPATH:+:$PYTHONPATH}"

fail() {
	echo "FAIL: $*" >&2
	[ -f "$TEST_DIR/stdout" ] && { echo "--- stdout ---" >&2; cat "$TEST_DIR/stdout" >&2; }
	[ -f "$TEST_DIR/stderr" ] && { echo "--- stderr ---" >&2; cat "$TEST_DIR/stderr" >&2; }
	[ -f "$TEST_DIR/requests.jsonl" ] && { echo "--- requests ---" >&2; cat "$TEST_DIR/requests.jsonl" >&2; }
	exit 1
}

# A case that needs what this platform cannot do reports it and is not run.
# CTest reads status 77 as a skip.
skip() {
	echo "SKIP: $*" >&2
	exit 77
}

# fyai_test_scratch: the scratch directory of a view for this case. A view replaces its
# scratch directory with a private tmpfs, so it must lie outside the project and must
# not hold the programs and libraries that fyai runs from: a build directory does.
# The directory is the case's own, and the cleanup removes it.
fyai_test_scratch() {
	TEST_SCRATCH="$FYAI_TMPDIR_BASE/$(basename "$TEST_DIR")-tmp"
	mkdir -p "$TEST_SCRATCH"
	export TMPDIR="$TEST_SCRATCH"
}

# fyai_test_on_exit COMMAND: run COMMAND when the case ends, before the sandbox
# goes. A case never sets its own EXIT trap: the harness owns that trap, and a
# trap set before or after fyai_test_setup replaces the other, which leaves the
# directory of the case or of the sandbox behind.
FYAI_TEST_EXIT_CMDS=()
fyai_test_on_exit() {
	FYAI_TEST_EXIT_CMDS+=("$1")
	trap fyai_test_cleanup EXIT
}

fyai_test_cleanup() {
	# A failing case must leave evidence: the next run destroys the
	# sandbox (captures, mock log, requests). This trap runs on every
	# exit, including a driver exception that never reaches fail().
	rc=$?
	if [ "$rc" -ne 0 ] && [ "$rc" -ne 77 ] && [ -n "$TEST_DIR" ] && \
	   [ -d "$TEST_DIR" ]; then
		# $TMPDIR points inside the sandbox itself by the time this
		# runs, so it must not be the keep fallback.
		keep_base="${FYAI_TEST_KEEPDIR:-/tmp}"
		keep_dir="$keep_base/fyai-failed-$(basename "$0" .sh)-$$"
		if mkdir -p "$keep_dir" 2>/dev/null && \
		   cp -r "$TEST_DIR"/. "$keep_dir"/ 2>/dev/null; then
			echo "kept: $keep_dir" >&2
		else
			echo "keep failed for $TEST_DIR" >&2
		fi
		[ -f "$TEST_DIR/stdout" ] && \
			{ echo "--- stdout ---" >&2; cat "$TEST_DIR/stdout" >&2; }
		[ -f "$TEST_DIR/stderr" ] && \
			{ echo "--- stderr ---" >&2; cat "$TEST_DIR/stderr" >&2; }
		[ -f "$TEST_DIR/requests.jsonl" ] && \
			{ echo "--- requests ---" >&2; cat "$TEST_DIR/requests.jsonl" >&2; }
		for cast in "$keep_dir"/recordings/*.cast; do
			[ -f "$cast" ] && echo "recording: $cast" >&2
		done
		for cap in "$TEST_DIR"/pty.out "$TEST_DIR"/*.out; do
			[ -f "$cap" ] || continue
			case "$cap" in
			*/sanitizer.log.*) continue ;;
			esac
			echo "--- $(basename "$cap") tail ---" >&2
			tail -c 4000 "$cap" >&2
		done
		if [ -f "$TEST_DIR/mock.log" ]; then
			echo "--- mock log ---" >&2
			tail -n 20 "$TEST_DIR/mock.log" >&2
		fi
	fi
	mock_stop_quiet
	# A new setup in the same case removes only its own sandbox.
	if [ -z "${FYAI_TEST_RESETUP:-}" ]; then
		for exit_cmd in ${FYAI_TEST_EXIT_CMDS[@]+"${FYAI_TEST_EXIT_CMDS[@]}"}; do
			eval "$exit_cmd" || true
		done
		FYAI_TEST_EXIT_CMDS=()
	fi
	[ -z "${TEST_SCRATCH:-}" ] || rm -rf "$TEST_SCRATCH"
	if [ -n "$TEST_DIR" ]; then
		fyai_sanitizer_report
		# Overlayfs work dirs lack write perms; chmod before removal.
		find "$TEST_DIR" -type d -path '*/.fyai/views' \
			-exec chmod -R u+rwx {} + 2>/dev/null || true
		rm -rf "$TEST_DIR"
		TEST_DIR=""
	fi
	# Fail after reporting sanitizer findings.
	if [ "${FYAI_SANITIZER_FAILED:-0}" = 1 ]; then
		FYAI_SANITIZER_FAILED=0
		exit 1
	fi
}

# Report sanitizer logs outside captured terminal output.
fyai_sanitizer_report() {
	local log
	local found=0

	for log in "$TEST_DIR"/sanitizer.log.*; do
		[ -f "$log" ] || continue
		[ -s "$log" ] || continue
		found=1
		echo "--- sanitizer report: $(basename "$log") ---" >&2
		cat "$log" >&2
	done
	if [ "$found" = 1 ]; then
		echo "FAIL: a sanitizer reported during this case" >&2
		FYAI_SANITIZER_FAILED=1
	fi
}

# A signal leaves no scratch behind: the shell runs the EXIT trap only on a
# normal exit, so a case stopped by a CTest timeout must clean up here.
fyai_test_signal() {
	local sig="$1"

	fyai_test_cleanup
	trap - "$sig"
	kill -s "$sig" $$
}

# pty_run OUTPUT PROGRAM [ARGS...] < SCRIPT
# Run PROGRAM on a pseudo-terminal as the YAML script on standard input says
# (doc/pty-driver.md), and keep what it sent in OUTPUT. The driver is the
# hidden verb of the binary under test. It records each run as an asciicast,
# named after the case and the script: in $FYAI_CAST_DIR when that is set, else
# in the sandbox, where a passing case removes it and a failing case keeps it
# with the rest of the sandbox. It keeps the trace variables to the program: a
# trace of the driver would count it as a start of the program. $PTY_CAST names
# the recording of the last run, for cast_grep and cast_screen.
pty_run() {
	local out="$1" script cast_dir
	local -a keep=()

	shift
	script="$(mktemp "$TEST_DIR/pty-script.XXXXXX")" || return 1
	cat >"$script" || return 1
	cast_dir="${FYAI_CAST_DIR:-$TEST_DIR/recordings}"
	mkdir -p "$cast_dir" || return 1
	PTY_CAST="$cast_dir/$(basename "$0" .sh)-${script##*/pty-script.}.cast"
	keep+=(--cast "$PTY_CAST")
	[ -z "${FYAI_TRACE+x}" ] || keep+=(--env "FYAI_TRACE=$FYAI_TRACE")
	[ -z "${FYAI_TRACE_LEVEL+x}" ] ||
		keep+=(--env "FYAI_TRACE_LEVEL=$FYAI_TRACE_LEVEL")
	# Interactive sessions run in a child worker; on reload the client keeps
	# its terminal UI and prints a restart notice instead of re-enabling the
	# keyboard protocol. Use Python rather than `sed -i` for macOS BSD sed
	# compatibility.
	"$PYTHON" -I - "$script" <<'PY' || return 1
import re
import sys

path = sys.argv[1]
text = open(path).read()
text = re.sub(r'^  - wait-count: "\\e\[>1u"\n[^\n]*\n',
              '  - wait-screen: the session restarted\n', text, flags=re.M)
open(path, "w").write(text)
PY
	env -u FYAI_TRACE -u FYAI_TRACE_LEVEL "$FYAI_BIN" __pty-driver \
		${keep[@]+"${keep[@]}"} "$script" "$out" "$@"
}

# cast_grep TEXT [--from MARKER] [--to MARKER] [--whole]
# Fail unless the screen of the last pty_run showed TEXT at some time, between
# the markers when they are given. A marker is "step N" of the script: the
# driver records it before the step acts. Text that was drawn over counts, so
# the check does not race the renderer; the script only paces the run.
cast_grep() {
	local text="$1"

	shift
	[ -n "${PTY_CAST:-}" ] || fail "cast_grep: no recording; run pty_run first"
	"$FYAI_BIN" cast grep "$PTY_CAST" "$text" "$@" >/dev/null ||
		fail "the screen did not show '$text'${1:+ ($*)}; recording: $PTY_CAST"
}

# cast_grep_not TEXT [--from MARKER] [--to MARKER] [--whole]
# Fail when the screen of the last pty_run showed TEXT at any time.
cast_grep_not() {
	local text="$1"

	shift
	[ -n "${PTY_CAST:-}" ] || fail "cast_grep_not: no recording; run pty_run first"
	! "$FYAI_BIN" cast grep "$PTY_CAST" "$text" "$@" >/dev/null 2>&1 ||
		fail "the screen showed '$text'${1:+ ($*)}; recording: $PTY_CAST"
}

# cast_screen [--at MARKER | --time SECONDS] [--text] [--mask PATTERN]...
# Write the screen of the last pty_run, at the marker, at the time or at the
# end, to the standard output: a checkpoint, or with --text the rows alone.
cast_screen() {
	[ -n "${PTY_CAST:-}" ] || fail "cast_screen: no recording; run pty_run first"
	"$FYAI_BIN" cast screen "$PTY_CAST" "$@"
}

# The sandbox without a project: scratch dir, redirected HOME/XDG_*, scrubbed
# provider env. A case that tests what fyai does with no arena uses this one.
fyai_test_setup_bare() {
	# A case can set up more than one time. Remove the sandbox of the
	# previous one, and keep making each new one beside it and not in it.
	# macOS $TMPDIR is long, and the header of the session shows the directory:
	# a long path pushes the indicators of the header off the screen.
	if [ -z "${FYAI_TMPDIR_BASE:-}" ] && [ "$(uname -s)" = Darwin ]; then
		FYAI_TMPDIR_BASE=/tmp
	fi
	: "${FYAI_TMPDIR_BASE:=${TMPDIR:-/tmp}}"
	if [ -n "$TEST_DIR" ]; then
		cd "$FYAI_TMPDIR_BASE" || exit 99
		FYAI_TEST_RESETUP=1 fyai_test_cleanup
	fi
	TEST_DIR="$(mktemp -d "$FYAI_TMPDIR_BASE/fyai-test-XXXXXX")" || exit 99
	export TEST_DIR
	trap fyai_test_cleanup EXIT
	for sig in HUP INT QUIT TERM; do
		trap "fyai_test_signal $sig" "$sig"
	done
	cd "$TEST_DIR" || exit 99
	# Fixture working directories must match getcwd(), including symlink resolution.
	TEST_DIR="$(pwd -P)" || exit 99
	export TEST_DIR

	# Every temporary file the run makes lands in the scratch dir, so the
	# cleanup removes it with the rest of the case.
	export TMPDIR="$TEST_DIR/tmp"
	mkdir -p "$TMPDIR"

	# Keep sanitizer output outside PTY captures.
	export ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}log_path=$TEST_DIR/sanitizer.log"
	# Treat undefined behavior as a fatal sanitizer finding.
	export UBSAN_OPTIONS="${UBSAN_OPTIONS:+$UBSAN_OPTIONS:}log_path=$TEST_DIR/sanitizer.log:print_stacktrace=1:halt_on_error=1"

	# FYAI_TEST_TRANSPORT=level-b (or auto) runs every case with credential
	# isolation on, as the compatibility gate of the transport.
	if [ -n "${FYAI_TEST_TRANSPORT:-}" ]; then
		export FYAI_TRANSPORT_ISOLATION="$FYAI_TEST_TRANSPORT"
	else
		unset FYAI_TRANSPORT_ISOLATION || true
	fi

	export HOME="$TEST_DIR/home"
	export XDG_STATE_HOME="$TEST_DIR/home/.local/state"
	export XDG_CONFIG_HOME="$TEST_DIR/home/.config"
	# Keep upward project discovery confined to the test directory.
	export FYAI_CEILING_DIRECTORIES="$(dirname "$TEST_DIR")"
	# System keyrings are shared across private HOME and XDG directories.
	export FYAI_AUTH_STORAGE=file
	mkdir -p "$HOME"
	unset OPENAI_API_KEY OPENROUTER_API_KEY DEEPSEEK_API_KEY ANTHROPIC_API_KEY \
	      GOOGLE_API_KEY OPENCODE_GO_API_KEY OPENCODE_API_KEY || true
}

# Create the sandbox: scratch dir, redirected HOME/XDG_*, scrubbed provider
# env, and a local .fyai so the arena walk-up lands here.
# catalog_pick PROVIDER [OPTION...]: "NAME ID" for each matching model of the
# catalogue, so that a case names no model. See tests/catalog_pick.py.
catalog_pick() {
	"$FYAI_BIN" catalog export --output json </dev/null |
		"$PYTHON" -I "$TESTS_DIR/catalog_pick.py" "$@"
}

fyai_test_setup() {
	fyai_test_setup_bare

	# Suppress host-dependent sandbox capability warnings (e.g. Landlock
	# net/cover) that would vary output across environments; sandbox report
	# tests unset this.
	export FYAI_TEST_NO_HOST_WARNINGS=1

	# The arena states the display a case runs under. The shipped defaults
	# are the page on the alternate screen with the mouse taken; a case
	# that tests them selects them, and every other case runs the page on
	# the whole normal screen (primary), where the scrollback of the terminal
	# holds what it reads. Slash-command output and the live
	# output of a call go to the pane, which most cases read; a case of the
	# transcript selects it. The project state of each turn and the diff
	# of each group of tool calls are on by default; a case of them selects
	# them, and every other case runs without their scans and diffs.
	printf 'sandbox_profile: none\ndisplay:\n  markdown: false\n  screen: primary\n  work_controls: none\n  work_zoom_rows: full\n  command_output: pane\n  tool_display: pane\n  idle_poll_ms: 100\nview:\n  track_project: false\n  tool_diff: false\n' > config.yaml
	${FYAI_VALGRIND} "$FYAI_BIN" init >/dev/null 2>&1 || fail "fyai init"
	rm -f config.yaml
}

# mock_start <scenario.json relative to tests/scenarios, or absolute>
mock_start() {
	local scenario="$1"

	[ -f "$scenario" ] || scenario="$SCENARIOS_DIR/$1"
	[ -f "$scenario" ] || fail "scenario not found: $1"

	rm -f "$TEST_DIR/port" "$TEST_DIR/requests.jsonl" "$TEST_DIR/served"
	# The previous scenario's server holds the same port until it dies:
	# a new bind in that window fails and the old server answers the
	# new leg with exhausted steps. Stop it first so the port is free.
	mock_stop_quiet
	# The mock writes a line to the FIFO of $FYAI_MOCK_NOTIFY for the port it
	# bound and for each request, when a reader has it open. The FIFO is in
	# a directory of its own: the project of a case holds no special file.
	# Open it before the mock starts, so no line is lost, and wait on it: a
	# read wakes when the mock writes, with no polling. The mock does not
	# hold the descriptor.
	if [ ! -d "${MOCK_NOTIFY_DIR:-}" ]; then
		MOCK_NOTIFY_DIR="$(mktemp -d "$FYAI_TMPDIR_BASE/fyai-mock-XXXXXX")"
		fyai_test_on_exit "rm -rf '$MOCK_NOTIFY_DIR'"
	fi
	FYAI_MOCK_NOTIFY="$MOCK_NOTIFY_DIR/notify"
	export FYAI_MOCK_NOTIFY
	rm -f "$FYAI_MOCK_NOTIFY"
	mkfifo "$FYAI_MOCK_NOTIFY" || fail "cannot make the FIFO of the mock"
	exec 7<>"$FYAI_MOCK_NOTIFY"
	# FYAI_MOCK_LOG=1 puts a line for each request in mock.log.
	"$FYAI_BIN" __mock-server ${FYAI_MOCK_LOG:+--log} "$scenario" "$TEST_DIR" \
		2>"$TEST_DIR/mock.log" 7<&- &
	MOCK_PID=$!

	# The deadline bounds a failure: a slow runner can stall for a while.
	local line=""
	while [ "$line" != port ]; do
		read -r -t $((60 * FYAI_TIMEOUT_SCALE)) -u 7 line ||
			fail "mock server did not bind: $(cat "$TEST_DIR/mock.log")"
	done
	exec 7<&-
	MOCK_PORT="$(cat "$TEST_DIR/port")"
	MOCK_URL="http://127.0.0.1:$MOCK_PORT"
	export MOCK_URL
}

# Stop the mock and assert the whole scenario was consumed.
mock_stop() {
	local expect="${1:-}"

	mock_stop_quiet
	if [ -n "$expect" ]; then
		local served
		served="$(cat "$TEST_DIR/served" 2>/dev/null || echo 0)"
		[ "$served" -eq "$expect" ] || \
			fail "expected $expect requests, served $served"
	fi
}

# Stop a mock server and wait until it is gone. A bare kill leaves the
# old server on its port until the signal lands; a new server started in
# that window fails its bind (SO_REUSEADDR still collides with a live
# listener) or the client reconnects to the dying server. Either way a
# later leg talks to exhausted scenario steps. Reap the child so the
# port is free before the next mock_start binds it.
mock_stop_quiet() {
	local pid="$MOCK_PID"
	MOCK_PID=""
	[ -n "$pid" ] || return 0
	kill "$pid" 2>/dev/null || true
	wait "$pid" 2>/dev/null || true
}

# fake_claude_install SCENARIO [NAME [LOG]]: make $TEST_DIR/bin/NAME (claude),
# a Claude Code CLI of tests/fake_claude.py that plays SCENARIO (in
# tests/scenarios, or a path) and logs to $FAKE_CLAUDE_LOG: LOG, else
# $TEST_DIR/NAME.log. fyai gives the CLI no environment of the case, so the
# wrapper names both files.
fake_claude_install() {
	local scenario="$1" name="${2:-claude}"

	[ -f "$scenario" ] || scenario="$SCENARIOS_DIR/$1"
	[ -f "$scenario" ] || fail "scenario not found: $1"
	FAKE_CLAUDE_LOG="${3:-$TEST_DIR/$name.log}"
	FAKE_CLAUDE="$TEST_DIR/bin/$name"
	mkdir -p "$TEST_DIR/bin"
	printf '#!/bin/sh\nexec %s %s %s %s "$@"\n' "$(command -v "$PYTHON")" \
		"$TESTS_DIR/fake_claude.py" "$scenario" "$FAKE_CLAUDE_LOG" \
		> "$FAKE_CLAUDE"
	chmod +x "$FAKE_CLAUDE"
}

# run_fyai [args...]: run fyai with the invariant test flags; capture output.
# The exit status lands in FYAI_STATUS (never aborts the case by itself).
run_fyai() {
	set +e
	# markdown is off via the arena config seeded by fyai_test_setup, not a
	# CLI flag: --set is a durable command op that needs an existing arena,
	# which the init/no-storage verbs don't have yet.
	${FYAI_VALGRIND} "$FYAI_BIN" -k test-key --color off "$@" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

# run_limited SECONDS command...: run a command, and stop it if it continues
# after the limit. `timeout(1)` is a GNU tool. A platform that does not have
# it must also report a command that does not stop by itself. The function
# returns the status of the command. A command that was stopped reports its
# signal.
run_limited() {
	local limit="$1" pid watch rc
	shift
	"$@" &
	pid=$!
	( sleep "$limit"; kill -TERM "$pid" 2>/dev/null ) &
	watch=$!
	set +e
	wait "$pid"
	rc=$?
	set -e
	kill -TERM "$watch" 2>/dev/null
	wait "$watch" 2>/dev/null
	return "$rc"
}

assert_status() {
	[ "$FYAI_STATUS" -eq "$1" ] || fail "exit status $FYAI_STATUS, expected $1"
}

assert_status_nonzero() {
	[ "$FYAI_STATUS" -ne 0 ] || fail "exit status 0, expected failure"
}

assert_stdout_contains() {
	grep -qF -- "$1" "$TEST_DIR/stdout" || fail "stdout missing: $1"
}

assert_stdout_not_contains() {
	grep -qF -- "$1" "$TEST_DIR/stdout" && fail "stdout unexpectedly has: $1" || true
}

assert_stderr_contains() {
	grep -qF -- "$1" "$TEST_DIR/stderr" || fail "stderr missing: $1"
}

assert_stderr_not_contains() {
	grep -qF -- "$1" "$TEST_DIR/stderr" && fail "stderr unexpectedly has: $1" || true
}

assert_file_content() {
	[ -f "$1" ] || fail "missing file: $1"
	[ "$(cat "$1")" = "$2" ] || fail "bad content in $1: $(cat "$1")"
}

# mock_watch: start counting the requests of the mock. Call it before the run
# that makes them, and start that run with 8<&- so that it does not hold the
# descriptor. The mock writes a line to a FIFO for each request, and this
# keeps the FIFO open, so no line is lost.
mock_watch() {
	exec 8<>"$FYAI_MOCK_NOTIFY"
	MOCK_SEEN=0
}

# wait_requests <count>: wait until the mock has recorded that many requests
# since mock_watch. The record is written before the delay of the step, thus a
# case that must act while a request is in flight waits for the record of it
# instead of guessing how long the run takes to get there. The read wakes when
# the mock writes; its deadline bounds a failure.
wait_requests() {
	local want="$1" line

	while [ "$MOCK_SEEN" -lt "$want" ]; do
		read -r -t $((300 * FYAI_TIMEOUT_SCALE)) -u 8 line ||
			fail "the mock recorded $MOCK_SEEN of $want requests"
		[ "$line" = request ] && MOCK_SEEN=$((MOCK_SEEN + 1))
	done
	return 0
}

# assert_request <index> <python-expression over r>
# r is the recorded request object {path, auth, content_type, body}.
# The expression must evaluate truthy.
assert_request() {
	local idx="$1" expr="$2"

	"$PYTHON" - "$TEST_DIR/requests.jsonl" "$idx" "$expr" <<'EOF' || fail "request assertion [$idx]: $expr"
import json, sys
path, idx, expr = sys.argv[1], int(sys.argv[2]), sys.argv[3]
reqs = [json.loads(l) for l in open(path)]
if idx >= len(reqs):
    sys.exit("request %d not recorded (%d total)" % (idx, len(reqs)))
r = reqs[idx]
if not eval(expr):
    sys.exit("assertion failed on request %d: %s\n%s" %
             (idx, expr, json.dumps(r, indent=2)))
EOF
}

# Assert that no request matches the Python expression over r.
assert_no_request() {
	local expr="$1"

	"$PYTHON" - "$TEST_DIR/requests.jsonl" "$expr" <<'EOF' || fail "a request matched (expected none): $expr"
import json, sys
path, expr = sys.argv[1], sys.argv[2]
reqs = [json.loads(l) for l in open(path)]
for i, r in enumerate(reqs):
    if eval(expr):
        sys.exit("request %d matched: %s\n%s" % (i, expr, json.dumps(r, indent=2)))
EOF
}

# assert_any_request <python-expression over r>: true for at least one request.
# Use when request order is not deterministic (e.g. concurrent MCP startup).
assert_any_request() {
	local expr="$1"

	"$PYTHON" - "$TEST_DIR/requests.jsonl" "$expr" <<'EOF' || fail "no request matched: $expr"
import json, sys
path, expr = sys.argv[1], sys.argv[2]
reqs = [json.loads(l) for l in open(path)]
if not any(eval(expr) for r in reqs):
    sys.exit("no request matched: %s\n%s" %
             (expr, json.dumps(reqs, indent=2)))
EOF
}

# assert_state <fyai dump/display args...> then grep the fixed string $LAST arg
assert_state_contains() {
	local needle="$1"; shift
	${FYAI_VALGRIND} "$FYAI_BIN" "$@" >"$TEST_DIR/state.out" 2>&1 || fail "fyai $* failed"
	grep -qF -- "$needle" "$TEST_DIR/state.out" || \
		{ cat "$TEST_DIR/state.out" >&2; fail "state missing: $needle"; }
}

assert_state_absent() {
	local needle="$1"; shift
	${FYAI_VALGRIND} "$FYAI_BIN" "$@" >"$TEST_DIR/state.out" 2>&1 || fail "fyai $* failed"
	grep -qF -- "$needle" "$TEST_DIR/state.out" && \
		{ cat "$TEST_DIR/state.out" >&2; fail "state unexpectedly has: $needle"; } || true
}

pass() {
	echo "PASS: $(basename "$0")"
	exit 0
}
