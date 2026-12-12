#!/bin/bash
# SPDX-License-Identifier: MIT
# A converter that fails leaves its placeholder crossed out: the same id is
# sent a second time as a blank image, and no PNG follows.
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
    --set tools=false \
    --set "media/convert=\"false\"" -m card-prov/card-model -i <<'PTY'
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
  - wait-count: "_Ga=T,U=1,f=24,"
    count: 2
  - type: "/exit"
PTY

"$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'EOF' || fail "the failed conversion is not shown"
import re, sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
# The format and the id of each transmit, in order: 24 is a placeholder.
sent = re.findall(r"\x1b_Ga=T,U=1,f=(\d+),(?:s=\d+,v=\d+,)?i=(\d+),", data)
if [f for f, i in sent] != ["24", "24"] or sent[0][1] != sent[1][1]:
    raise SystemExit("sent %r" % sent)
EOF

mock_stop 1
pass
