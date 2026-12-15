#!/bin/bash
# SPDX-License-Identifier: MIT
# A long text from the editor of the prompt is the prompt whole: the editor
# writes 1000 lines of 100 bytes, and the request carries all of them.
set -eu
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
# Keep the FIFO outside both the project and the private /tmp: a view covers
# the scratch directory with an empty tmpfs.
fyai_test_scratch
MOCK_NOTIFY_DIR="$(mktemp -d "$TEST_SCRATCH/fyai-mock-XXXXXX")"
export MOCK_NOTIFY_DIR

mock_start chat_stream.json
mkfifo "$MOCK_NOTIFY_DIR/release" || fail "cannot make the FIFO"
cat >"$TEST_DIR/editor.sh" <<EOF
#!/bin/sh
printf 'EDITOR-RUNNING\n'
read -r _ <"$MOCK_NOTIFY_DIR/release"
awk 'BEGIN { for (i = 0; i < 999; i++) printf "%04d%095d\n", i, 0;
	     printf "END-OF-TEXT%088d\n", 0 }' >"\$1"
EOF
chmod +x "$TEST_DIR/editor.sh"

EDITOR="$TEST_DIR/editor.sh" \
pty_run "$TEST_DIR/large.out" \
    "$FYAI_BIN" -b editor-large -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set display/screen=primary \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
steps:
  - write: "\a"
  - wait: EDITOR-RUNNING
    timeout: 6
  - touch: "${MOCK_NOTIFY_DIR}/release"
  - wait: END-OF-TEXT
    timeout: 6
  - write: "\n"
  - wait: Streaming hello from the mock.
    timeout: session
PTY
assert_request 0 \
    'len(r["body"]["messages"][-1]["content"].rstrip("\n")) == 99999'
assert_request 0 \
    'r["body"]["messages"][-1]["content"].split("\n")[999].startswith("END-OF-TEXT")'
mock_stop 1

pass
