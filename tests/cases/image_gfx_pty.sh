#!/bin/bash
# SPDX-License-Identifier: MIT
# A terminal that draws kitty graphics gets the PNG attachment under the card:
# the image is sent one time as a virtual placement, and the transcript holds
# a grid of placeholder cells whose colour is the id of the image.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start responses_basic.json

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
    --set display/markdown=true --set display/stream=false \
    --set tools=false -m card-prov/card-model -i <<'PTY'
rows: 40
cols: 140
graphics: true
timeout: 30
wait_timeout: 15
steps:
  - type: "/image add shot.png"
  - wait-screen: attached
  - type: "what is this?"
  - wait-screen: "image: PNG 1024x768"
  - wait: Hello from the mock responses provider.
    timeout: session
  - type: "/exit"
PTY

# The image is sent in one placement, and the placeholders fill its box: a
# 1024x768 image on cells of 8x16 pixels, at most 80 columns and 20 rows.
"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "the image is not drawn"
import sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
# A 1024x768 image on cells of 8x16 pixels, at most 80 columns and 20 rows.
if list(images.values()) != [(54, 20)]:
    raise SystemExit("sent %r" % images)
if data.count("\x1b_Ga=T") != 1:
    raise SystemExit("the image was sent more than once")
EOF

mock_stop 1
pass
