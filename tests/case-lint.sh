#!/bin/bash
# SPDX-License-Identifier: MIT
# A `#` comment inside a `\`-continued shell statement breaks the
# continuation: the assignments before it become bare shell variables
# (never exported to the driver), and the steps after it still run.
# The driver then runs on defaults and fails minutes later describing
# only the symptom. Keep comments above the statement, never inside it.
set -eu

cases_dir="$(cd "$(dirname "$0")/cases" && pwd)"
bad=0

# One awk over every case: a process per file made this the slowest case
# under load.
if ! awk 'FNR == 1 {prev_cont = 0}
	prev_cont && /^[[:space:]]*#/ {
		if (!(FILENAME in seen)) {
			print "case-lint: comment inside continuation: " FILENAME > "/dev/stderr"
			seen[FILENAME] = 1
		}
		print FILENAME":"FNR": "$0 > "/dev/stderr"; bad = 1
	}
	{prev_cont = (/\\$/ ? 1 : 0)}
	END {exit bad}' "$cases_dir"/*.sh; then
	bad=1
fi

# The driver reads a YAML script (doc/pty-driver.md) and checks it before the
# session starts. An FYAI_PTY_ variable in front of pty_run is not read by the
# driver, so the case would run on defaults and prove less than it says.
# pty_resize.py and the emoji model of screen.py read their own variables.
if grep -n 'FYAI_PTY_' "$cases_dir"/*.sh |
	grep -v -e '/shell_tty_resize\.sh:' -e '/ui_page_emoji_width\.sh:' >&2; then
	echo "case-lint: FYAI_PTY_ variable in a case (above)" >&2
	bad=1
fi

# A case waits for a state and never for a time. The sleep step exists for the
# driver self-test of a wait that is itself under test.
if grep -n '^[[:space:]]*- sleep:' "$cases_dir"/*.sh >&2; then
	echo "case-lint: sleep step in a case (above)" >&2
	bad=1
fi

# The harness owns the EXIT trap. A trap that a case sets replaces the one of
# the harness, or is replaced by it at fyai_test_setup, and a directory is left
# behind: a case registers its cleanup with fyai_test_on_exit.
if grep -n '^[[:space:]]*trap .*[[:space:]]EXIT[[:space:]]*$' "$cases_dir"/*.sh >&2; then
	echo "case-lint: EXIT trap in a case, use fyai_test_on_exit (above)" >&2
	bad=1
fi

[ "$bad" = 0 ] || exit 1
echo "PASS: case-lint.sh"
