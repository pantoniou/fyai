#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a streamed assistant answer renders a standalone local image in
# place of its Markdown line.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start image_answer_stream.json

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/shot.png"

cat > catalog.yaml <<EOF
models:
- name: card-model
  modalities: [text, image]
  capabilities: []
providers:
- name: card-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: responses
    endpoint: /v1/responses
  models:
  - canonical_id: card-model
    provider_model_id: card-model
EOF
run_fyai catalog import catalog.yaml
assert_status 0

export OPENAI_API_KEY=test-key
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set tools=false -m card-prov/card-model -i <<'PTY'
rows: 60
cols: 140
graphics: true
timeout: 30
wait_timeout: 15
steps:
  - type: "show me"
  - wait: the end
    timeout: session
  # The image can follow the text: leave only when it is drawn.
  - wait-frame: "_Ga=T,U=1,f=100,"
  - type: "/exit"
PTY

# Expect one kitty graphics placement filling a 54x20 cell box for a 1024x768
# PNG on 8x16 cells (bounded by 80 columns and 20 rows).
"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "image did not render"
import sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
if list(images.values()) != [(54, 20)]:
    raise SystemExit("sent %r" % images)
if data.count("\x1b_Ga=T") != 1:
    raise SystemExit("sent image more than once")
if "![A blue" in data:
    raise SystemExit("rendered Markdown image line as plain text")
EOF

mock_stop 1
pass
