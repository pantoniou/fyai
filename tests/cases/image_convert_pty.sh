#!/bin/bash
# SPDX-License-Identifier: MIT
# A GIF is not drawn by the terminal: media/convert makes a PNG of it. The
# converter here waits on a FIFO: the answer of the model and a placeholder
# show while it waits, and the PNG then takes the place of the placeholder
# under the same id.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start responses_basic.json

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/shot.png"
printf 'GIF89a\x00\x04\x00\x03\x80\x00\x00\x00\x00\x00\xff\xff\xff\x3b' \
    >"$TEST_DIR/shot.gif"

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

mkfifo "$TEST_DIR/gate.fifo" || fail "cannot make the FIFO"

export OPENAI_API_KEY=test-key
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=false \
    --set "media/convert=\"cat $TEST_DIR/gate.fifo $TEST_DIR/shot.png\"" -m card-prov/card-model -i <<'PTY'
rows: 40
cols: 140
graphics: true
timeout: 40
wait_timeout: 15
steps:
  - type: "/image add shot.gif"
  - wait-screen: attached
  - type: "what is this?"
  - wait-screen: "image: GIF 1024x768"
  - wait: Hello from the mock responses provider.
    timeout: session
  - wait-raw: "_Ga=T,U=1,f=24,"
  - touch: gate.fifo
  - wait-raw: "_Ga=T,U=1,f=100,"
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "the image is not drawn"
import re, sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
# The format and the id of each transmit, in order: 24 is a placeholder.
sent = re.findall(r"\x1b_Ga=T,U=1,f=(\d+),(?:s=\d+,v=\d+,)?i=(\d+),", data)
if [f for f, i in sent] != ["24", "100"] or sent[0][1] != sent[1][1]:
    raise SystemExit("sent %r" % sent)
if list(images.values()) != [(54, 20)]:
    raise SystemExit("boxes %r" % images)
EOF

mock_stop 1
pass
