#!/bin/bash
# SPDX-License-Identifier: MIT
# A project on another filesystem, linked from the home directory, reads as
# ~/link/... in the header, not as its canonical path.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# The project lives outside the home and a link in the home leads to it.
mkdir -p "$TEST_DIR/disk/proj" "$HOME"
ln -s "$TEST_DIR/disk" "$HOME/work"

cd "$TEST_DIR/disk/proj"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark --set display/markdown=true \
    -m mock-model -i <<'PTY' >/dev/null 2>&1 || true
cols: 100
timeout: 20
steps:
  - type: ""
  - wait: "~/work/proj"
    timeout: session
PTY
cd "$TEST_DIR"

grep -a -q '~/work/proj' "$TEST_DIR/pty.out" || \
    fail "the header did not abbreviate a home reached through a link"
grep -a -q " · .*$TEST_DIR/disk/proj" "$TEST_DIR/pty.out" && \
    fail "the header named the canonical path"

pass
