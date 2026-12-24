#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a paste reaches the program of a tile in the markers of
# bracketed paste when the program asked for them, and bare when it did not.
# The paste is longer than the parser holds, thus it comes in parts, and the
# program must see one paste: one start marker before it and one end after.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
PASTE=$(printf '%*s' 20000 '' | tr ' ' x)
# The program counts the x of the paste and the start markers up to the Z at
# its end, and tells whether the next record starts with the end marker. The
# Z typed after the paste ends the next record.
cat >"$TEST_DIR/prog.sh" <<'EOF'
#!/bin/sh
stty raw -echo
[ "$1" = on ] && printf '\033[?2004h'
echo ready-to-paste
awk 'BEGIN { RS = "Z" }
     NR == 1 { n = gsub(/x/, ""); m = gsub(/\033\[200~/, "") }
     NR == 2 { e = gsub(/\033\[201~/, ""); print "got", n, "starts", m, "ends", e; exit }'
EOF
chmod +x "$TEST_DIR/prog.sh"

session()
{
	local mode="$1"

	pty_run "$TEST_DIR/$mode.out" "$FYAI_BIN" -k test-key -m mock-model -i <<PTY
timeout: 40
steps:
  - type: "!'$TEST_DIR/prog.sh' $mode"
  - wait-screen: ready-to-paste
    timeout: session
  - write: "\e[200~${PASTE}Z\e[201~"
  - write: "Z"
  - wait-screen: "got "
    timeout: session
  # Keys go to the program until fyai sees that it ended.
  - wait-screen: "Esc closes"
    timeout: session
  - write: "\\e"
  - type: /exit
PTY
}

session on
grep -aq "got 20000 starts 1 ends 1" "$TEST_DIR/on.out" ||
	fail "the program did not get one bracketed paste: $(grep -ao 'got [0-9a-z ]*' "$TEST_DIR/on.out" | tail -1)"
session off
grep -aq "got 20000 starts 0 ends 0" "$TEST_DIR/off.out" ||
	fail "the program got markers it did not ask for: $(grep -ao 'got [0-9a-z ]*' "$TEST_DIR/off.out" | tail -1)"
pass
