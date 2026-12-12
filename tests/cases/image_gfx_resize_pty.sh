#!/bin/bash
# SPDX-License-Identifier: MIT
# The width of the window changes: the card is drawn again at the new width,
# and the image is sent for the box of that width, as an image of its own. The
# rows of the first width keep theirs.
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
  - resize: 40
  - wait-screen: "what is this?"
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "the image is not drawn at the new width"
import sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
boxes = list(images.values())
if len(boxes) != 2 or boxes[0] != (54, 20):
    raise SystemExit("sent %r" % boxes)
# The view is a little narrower than the window of 40 columns, and the box
# keeps the ratio of the image.
cols, rows = boxes[1]
if not 30 <= cols <= 40 or rows != (cols * 8 * 3 // 4 + 15) // 16:
    raise SystemExit("box %dx%d does not fit 40 columns" % (cols, rows))
EOF

mock_stop 1
pass
