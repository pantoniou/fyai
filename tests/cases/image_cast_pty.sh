#!/bin/bash
# SPDX-License-Identifier: MIT
# The image that the user sends is drawn inside the bubble of the card, after
# the rail, and --cast records it: the recording holds the graphics command
# and the placeholder cells, so that a replay shows the image.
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
    "$FYAI_BIN" -k test-key --theme dark --cast "$TEST_DIR/run.cast" \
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
"$PYTHON" -I - "$TEST_DIR/pty.out" "$TEST_DIR/run.cast" "$TESTS_DIR" <<'EOF' || fail "the image is not in the bubble or the recording"
import json, re, sys
sys.path.insert(0, sys.argv[3])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
if list(images.values()) != [(54, 20)]:
    raise SystemExit("sent %r" % images)
# Each row of the image stands after the rail of the card.
P = "\U0010EEEE"
rows = [l for l in data.split("\n") if P in l]
railed = [l for l in rows if "\u2502" in l[:l.index(P)]]
if len(railed) < 20:
    raise SystemExit("%d of %d image rows are in the bubble" % (len(railed), len(rows)))
# The recording: its output events hold the same graphics command and cells.
events = [json.loads(l) for l in open(sys.argv[2]).read().splitlines()[1:]]
out = "".join(e[2] for e in events if e[1] == "o")
rec_images, rec_cells = __import__("gfx_cells").scan(out)
if rec_images != images:
    raise SystemExit("the recording holds %r, the terminal got %r" % (rec_images, images))
if sum(rec_cells.values()) < 54 * 20:
    raise SystemExit("the recording holds %d cells" % sum(rec_cells.values()))
EOF

mock_stop 1
pass
