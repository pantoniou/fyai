#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a bracketed paste of a shell-quoted image file path attaches the
# image and substitutes [image 1] in the input line, while non-image paths and
# plain text stay verbatim.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mkdir -p "$TEST_DIR/up"
printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/up/Screenshot from 2026.png"
printf 'just words\n' >"$TEST_DIR/up/notes.txt"
export UP="$TEST_DIR/up"

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark -i <<'PTY'
rows: 30
cols: 140
timeout: 30
wait_timeout: 15
steps:
  - write: "see \e[200~${UP}/Screenshot\\ from\\ 2026.png\e[201~ now"
  - wait-input: "see [image 1]  now"
  - write: "\x15"
  - write: "\e[200~${UP}/notes.txt\e[201~"
  - wait-input: "notes.txt"
  - write: "\x15"
  - write: "\e[200~plain text\e[201~"
  - wait-input: "plain text"
  - write: "\x15"
  - type: "/image list"
  - wait-screen: Attachments
  - wait-screen: Screenshot from 2026.png
  - wait-screen: 1024x768
  - type: "/exit"
PTY

pass
