#!/bin/bash
# SPDX-License-Identifier: MIT
# `wait:` finds text that is on the window, not only in the bytes that came.
# A redraw writes the cells that changed: "first done." becomes "third done."
# by writing "third" over "first", and the bytes never hold "third done.".
# `wait-raw:` is the bytes alone, and does not find it.
set -eu
. "$(dirname "$0")/../harness.sh"
fyai_test_setup

cat >prog.sh <<'SH'
stty -echo
printf 'READY\n\033[?2026hfirst done.\033[?2026l'
read -r a
printf '\033[?2026h\rthird\033[?2026l'
read -r b
SH

pty_run "$TEST_DIR/ok.out" /bin/sh prog.sh <<'PTY' || fail "wait: did not find the text on the window"
ready: READY
steps:
  - wait: first done.
  - type: go
  - wait: third done.
PTY

if pty_run "$TEST_DIR/raw.out" /bin/sh prog.sh <<'PTY' >/dev/null 2>&1; then
ready: READY
timeout: 3
steps:
  - wait-raw: first done.
  - type: go
  - wait-raw: third done.
PTY
	fail "wait-raw: found text that the bytes never held"
fi
pass
