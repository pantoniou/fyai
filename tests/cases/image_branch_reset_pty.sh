#!/bin/bash
# SPDX-License-Identifier: MIT
# The images that are kept belong to one branch. After a switch to another
# branch they are forgotten: a change of width sends only the image that was
# attached there, and the inherited card keeps its text.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# Two turns take two answers.
"$PYTHON" -I - "$SCENARIOS_DIR/responses_basic.json" >"$TEST_DIR/two.json" <<'EOF'
import json, sys
s = json.load(open(sys.argv[1]))
s["steps"] *= 2
json.dump(s, sys.stdout)
EOF
mock_start "$TEST_DIR/two.json"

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

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x02\x00\x00\x00\x02\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/second.png"

export OPENAI_API_KEY=test-key
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=false \
    --set tools=false -m card-prov/card-model -i <<'PTY'
rows: 90
cols: 140
graphics: true
timeout: 40
wait_timeout: 15
steps:
  - type: "/image add shot.png"
  - wait-screen: attached
  - type: "first"
  - wait-screen: "image: PNG 1024x768"
  - wait: Hello from the mock responses provider.
    timeout: session
  - type: "/branch new side"
  - wait-screen: "side"
  - type: "/image add second.png"
  - wait-screen: attached
  - type: "second"
  - wait-raw: "_Ga=T,U=1,f=100,"
  - wait-count: Hello from the mock responses provider.
    count: 2
    timeout: session
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 2
  # The image goes out before the frame that draws its cells: a resize
  # at that point would clip them.
  - wait-frame: "_Ga=T,U=1,f=100,"
  - resize: 40
  - wait-count: "_Ga=T,U=1,f=100,"
    count: 3
  - wait-frame: "_Ga=T,U=1,f=100,"
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "the images of the other branch are kept"
import re, sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
# The format and the id of each transmit, in order: 24 is a placeholder.
sent = re.findall(r"\x1b_Ga=T,U=1,f=(\d+),(?:s=\d+,v=\d+,)?i=(\d+),", data)
boxes = list(images.values())
if len(boxes) != 3 or boxes[2][1] != (boxes[2][0] * 8 + 15) // 16:
    raise SystemExit("boxes %r: the third is not the square image" % boxes)
EOF

mock_stop 2
pass
