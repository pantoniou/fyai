#!/bin/bash
# SPDX-License-Identifier: MIT
# `cast screen` and `cast grep` play a recording of the PTY driver into its
# screen model. A program draws FIRST, clears the screen and draws SECOND:
# grep finds text that was drawn over, the markers of the steps bound the
# search, and screen shows the window at a marker or at a time.
set -eu
. "$(dirname "$0")/../harness.sh"
fyai_test_setup

# Each screen is a synchronized update, as the driver and the replay expect.
cat >prog.sh <<'SH'
stty -echo
printf 'READY\n'
read -r a
printf '\033[?2026h\033[2J\033[HFIRST\n\033[?2026l'
read -r b
printf '\033[?2026h\033[2J\033[HHALF'
head -c 1100000 /dev/zero | tr '\0' '\r'
printf 'SECOND\n\033[?2026l'
read -r c
SH

pty_run "$TEST_DIR/pty.out" /bin/sh prog.sh <<'PTY' || fail "the program did not run"
ready: READY
steps:
  - type: one
  - wait-screen: FIRST
  - type: two
  - wait-screen: SECOND
  - type: three
PTY

# Text that was drawn over counts; text that was never drawn does not.
cast_grep FIRST
cast_grep SECOND
cast_grep_not THIRD
# A frame in pieces is not seen: HALF was drawn over before its frame ended.
# The frame is larger than the recording holds back (src/front/fyai_cast.c),
# so it is recorded in pieces, and the replay waits for its end.
cast_grep_not HALF
cast_grep FIRST --whole

# The markers bound the search: what left the screen before --from does not
# count, and what came after --to does not either.
cast_grep_not FIRST --from "step 5"
cast_grep SECOND --from "step 5"
cast_grep_not SECOND --to "step 3"
cast_grep FIRST --to "step 3"

# The screen at a marker, by its number alone or by its whole label.
cast_screen --at "step 5" --text >at5.txt || fail "cast screen --at failed"
grep -qx SECOND at5.txt || fail "the screen at step 5 did not show SECOND"
! grep -q FIRST at5.txt || fail "the screen at step 5 still showed FIRST"
cast_screen --at "step 3: type two" --text >at3.txt ||
	fail "cast screen took no whole label"
grep -qx FIRST at3.txt || fail "the screen at step 3 did not show FIRST"

# A short label is read whole: the driver records "exit" before it ends the
# program, when the screen still shows SECOND.
cast_screen --at exit --text >atexit.txt || fail "cast screen took no short label"
grep -qx SECOND atexit.txt || fail "the screen at exit did not show SECOND"

# A checkpoint has the rows and the cursor; a mask hides what it matches.
cast_screen --at "step 5" --mask 'SEC[A-Z]+' >cp.txt || fail "cast screen failed"
grep -qx 'R|??????' cp.txt || fail "the mask did not hide SECOND"
grep -q '^C|' cp.txt || fail "the checkpoint has no cursor"

# The time of a find is a point that screen takes.
t=$("$FYAI_BIN" cast grep "$PTY_CAST" SECOND --output json |
	"$PYTHON" -I -c 'import json, sys; print(json.load(sys.stdin)["time"])')
[ -n "$t" ] || fail "cast grep showed no time"
cast_screen --time "$t" --text >att.txt || fail "cast screen --time failed"
grep -qx SECOND att.txt || fail "the screen at the time of the find did not show SECOND"

# A marker that is not there, and two points at once, are errors.
! "$FYAI_BIN" cast screen "$PTY_CAST" --at "step 99" >/dev/null 2>err.txt ||
	fail "a missing marker was not an error"
grep -q "has no marker 'step 99'" err.txt || fail "the error did not name the marker"
! "$FYAI_BIN" cast grep "$PTY_CAST" FIRST --from "step 99" >/dev/null 2>&1 ||
	fail "a missing --from marker was not an error"
! "$FYAI_BIN" cast screen "$PTY_CAST" --at "step 3" --time 1 >/dev/null 2>&1 ||
	fail "--at with --time was not an error"

# "step 1" is not "step 10": a marker is named up to its colon.
! "$FYAI_BIN" cast screen "$PTY_CAST" --at "step" >/dev/null 2>&1 ||
	fail "a prefix of a label matched a marker"
pass
