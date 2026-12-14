#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a key bound to fyai.image.paste and an empty bracketed paste
# both attach the clipboard image and insert [image N] at the cursor. Because
# this PTY does not implement OSC 5522, fyai falls back to local clipboard
# helpers (stubbed with pngpaste). When the clipboard has no image, fyai leaves
# the input line unchanged and reports the cause.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
unset WAYLAND_DISPLAY DISPLAY || true
mkdir -p "$TEST_DIR/bin"
printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/shot.png"
cat >"$TEST_DIR/bin/pngpaste" <<EOF
#!/bin/sh
cat "$TEST_DIR/shot.png"
EOF
chmod +x "$TEST_DIR/bin/pngpaste"
export PATH="$TEST_DIR/bin:$PATH"

"$FYAI_BIN" --set 'display/keys={prompt: {Ctrl-v: fyai.image.paste}}' >/dev/null 2>&1 ||
	fail "bind the key"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark -i <<'PTY'
rows: 30
cols: 140
timeout: 30
wait_timeout: 15
steps:
  - write: "look at "
  - write: "\e[200~\e[201~"
  - wait-input: "look at [image 1]"
  - write: "\x16"
  - wait-input: "look at [image 1] [image 2]"
  - write: "now"
  - wait-input: "look at [image 1] [image 2] now"
  - write: "\x15"
  - type: "/image list"
  - wait-screen: Attachments
  - wait-screen: 1024x768
  - type: "/exit"
PTY

# Empty clipboard: keep the input line unchanged and surface the diagnostic.
cat >"$TEST_DIR/bin/pngpaste" <<'EOF'
#!/bin/sh
exit 0
EOF

pty_run "$TEST_DIR/pty-none.out" \
    "$FYAI_BIN" -k test-key --theme dark -i <<'PTY'
rows: 30
cols: 140
timeout: 30
wait_timeout: 15
steps:
  - write: "text"
  - write: "\e[200~\e[201~"
  - wait-screen: could not read an image from the clipboard
  - wait-input: "text"
  - type: "/exit"
PTY

pass
