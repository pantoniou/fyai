#!/bin/bash
# SPDX-License-Identifier: MIT
# record.sh - record the README demos against the mock provider.
#
#   doc/demos/record.sh [-b FYAI] [-o DIR] [-n] [-k] [NAME...]
#
# Each demo is a directory doc/demos/NAME with:
#   scenario.yaml  the replies of the mock provider (doc/mock-provider.md)
#   script.yaml    the keys and waits (doc/pty-driver.md, plus `pause`)
#   config.yaml    optional configuration lines added at `fyai init`
#   setup.sh       optional; sourced in the project before `fyai init`
#   args           optional; extra arguments of fyai -i, one on each line
#   command        optional; the arguments of fyai in place of -i ARGS
#   after-init.sh  optional; sourced in the project after `fyai init`
#
# The output is DIR/NAME.cast and DIR/NAME.gif (default doc/img/demos).
# -n skips the GIF. -k keeps each sandbox. With no NAME, every demo is
# recorded. The demos run in a private sandbox of the test harness and need
# no API key.
set -eu

here="$(cd "$(dirname "$0")" && pwd)"
top="$(cd "$here/../.." && pwd)"
fyai="$top/build/fyai"
outdir="$top/doc/img/demos"
gif=1
keep=

while getopts "b:o:nkh" opt; do
	case "$opt" in
	b) fyai="$OPTARG" ;;
	o) outdir="$OPTARG" ;;
	n) gif= ;;
	k) keep=1 ;;
	*)
		sed -n '3,17p' "$0" | sed 's/^# \{0,1\}//'
		exit 2
		;;
	esac
done
shift $((OPTIND - 1))

[ -x "$fyai" ] || { echo "record: no fyai at $fyai (-b)" >&2; exit 2; }
fyai="$(cd "$(dirname "$fyai")" && pwd)/$(basename "$fyai")"
mkdir -p "$outdir"
outdir="$(cd "$outdir" && pwd)"
if [ -n "$gif" ] && ! command -v agg >/dev/null; then
	echo "record: agg is not installed; use -n for the cast only" >&2
	exit 2
fi

if [ $# -eq 0 ]; then
	for d in "$here"/*/; do
		[ -f "$d/script.yaml" ] && set -- "$@" "$(basename "$d")"
	done
fi

# One demo in its own process: the harness sets traps and a sandbox.
record_one() {
	local name="$1" dir="$here/$1" raw

	FYAI_BIN="$fyai"
	FYAI_MOCK_LOG=1
	# The sandbox cannot confine tools under /tmp: make the demo sandboxes
	# beside the binary.
	mkdir -p "$(dirname "$fyai")/demos-tmp"
	FYAI_TMPDIR_BASE="$(dirname "$fyai")/demos-tmp"
	. "$top/tests/harness.sh"
	fyai_test_setup_bare
	[ -z "$keep" ] || fyai_test_on_exit \
		"cp -r '$TEST_DIR' '${TMPDIR%/tmp}-$name-kept' && echo 'record: kept ${TMPDIR%/tmp}-$name-kept' >&2"
	# The status row shows the project as ~/src/NAME.
	mkdir -p "$HOME/src/${FYAI_DEMO_PROJECT:-libfyaml}"
	cd "$HOME/src/${FYAI_DEMO_PROJECT:-libfyaml}"
	export FYAI_TEST_NO_HOST_WARNINGS=1
	if [ -f "$dir/scenario.yaml" ]; then
		"$PYTHON" -I "$here/demo.py" scenario "$dir/scenario.yaml" \
			"$TEST_DIR/scenario.json"
		mock_start "$TEST_DIR/scenario.json"
	else
		MOCK_URL=http://127.0.0.1:9
	fi
	export FYAI_DEMO_KEY=demo-key
	[ ! -f "$dir/setup.sh" ] || . "$dir/setup.sh"
	{
		printf '%s\n' "model: ${FYAI_DEMO_MODEL:-demo-model}" "api: chat-completions" \
			"api_url: $MOCK_URL/v1/chat/completions" \
			"api_key: { type: env, value: FYAI_DEMO_KEY }" \
			"tools: true"
		[ ! -f "$dir/config.yaml" ] || cat "$dir/config.yaml"
	} >"$TEST_DIR/init.yaml"
	cp "$TEST_DIR/init.yaml" config.yaml
	"$FYAI_BIN" init >/dev/null 2>&1 || fail "fyai init: $name"
	rm -f config.yaml
	[ ! -f "$dir/after-init.sh" ] || . "$dir/after-init.sh"

	local -a args=(-i)
	if [ -f "$dir/command" ]; then
		mapfile -t args <"$dir/command"
	elif [ -f "$dir/args" ]; then
		mapfile -t args -O 1 <"$dir/args"
	fi
	"$PYTHON" -I "$here/demo.py" lower "$dir/script.yaml" \
		"$TEST_DIR/script.json" "$TEST_DIR/pauses.json"
	raw="$TEST_DIR/raw.cast"
	# The tools cannot write in the temporary directory of the sandbox.
	"$FYAI_BIN" __pty-driver --env COLORTERM=truecolor \
		--env TERM=xterm-256color --env TMPDIR=/tmp --cast "$raw" \
		"$TEST_DIR/script.json" "$TEST_DIR/pty.out" \
		"$FYAI_BIN" ${args[@]+"${args[@]}"} ||
		fail "the demo $name did not run; see $raw"
	"$PYTHON" -I "$here/demo.py" retime "$raw" "$TEST_DIR/pauses.json" \
		"$outdir/$name.cast"
	mock_stop_quiet
	if [ -n "$gif" ]; then
		agg --quiet --theme monokai --font-size 14 --last-frame-duration 3 \
			--idle-time-limit 10 \
			"$outdir/$name.cast" "$outdir/$name.gif"
	fi
	echo "record: $outdir/$name.cast${gif:+ $outdir/$name.gif}"
}

status=0
for name in "$@"; do
	[ -f "$here/$name/script.yaml" ] ||
		{ echo "record: no demo $name" >&2; status=1; continue; }
	( record_one "$name" ) || status=1
done
exit "$status"
