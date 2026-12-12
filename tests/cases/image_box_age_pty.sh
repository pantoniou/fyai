#!/bin/bash
# SPDX-License-Identifier: MIT
# Each width of the window can give a box of its own. Only a few stay in the
# terminal: the box drawn longest ago is deleted.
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

export OPENAI_API_KEY=test-key
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=false -m card-prov/card-model -i <<'PTY'
rows: 40
cols: 140
graphics: true
timeout: 40
wait_timeout: 15
steps:
  - type: "/image add shot.png"
  - wait-screen: attached
  - type: "what is this?"
  - wait-screen: "image: PNG 1024x768"
  - wait: Hello from the mock responses provider.
    timeout: session
  - resize: 50
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 2
  - frame: 2
  - resize: 44
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 3
  - frame: 2
  - resize: 38
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 4
  - frame: 2
  - resize: 32
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 5
  - frame: 2
  - resize: 26
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 6
  - frame: 2
  - wait-raw: "_Ga=d,d=I,"
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "old boxes are not freed"
import re, sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
# The format and the id of each transmit, in order: 24 is a placeholder.
sent = re.findall(r"\x1b_Ga=T,U=1,f=(\d+),(?:s=\d+,v=\d+,)?i=(\d+),", data)
gone = re.findall(r"\x1b_Ga=d,d=I,i=(\d+),", data)
ids = [i for f, i in sent]
# Six boxes and room for four: the two oldest are deleted, in order.
if len(ids) != 6 or gone != ids[:2]:
    raise SystemExit("sent %r, deleted %r" % (ids, gone))
EOF

mock_stop 1
pass
