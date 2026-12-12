#!/bin/bash
# SPDX-License-Identifier: MIT
# The image in the bubble of the card stands where the theme says: ember
# centres it, catppuccin leaves it at the left. The rows are measured from the
# left edge to the first cell.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# Two sessions take two answers.
"$PYTHON" -I - "$SCENARIOS_DIR/responses_basic.json" >"$TEST_DIR/two.json" <<'PYS'
import json, sys
s = json.load(open(sys.argv[1]))
s["steps"] *= 2
json.dump(s, sys.stdout)
PYS
mock_start "$TEST_DIR/two.json"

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

# run THEME: the column of the first cell of the rows of the image.
run() {
    pty_run "$TEST_DIR/pty.out" \
        "$FYAI_BIN" -k test-key --theme "$1" \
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
    "$PYTHON" -I - "$TEST_DIR/pty.out" <<'PYX'
import re, sys
data = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
data = re.sub(r"\x1b_G[^\x1b]*\x1b\\", "", data)
data = re.sub(r"\x1b\[[0-9;:?]*[A-Za-z]", "", data)
P = "\U0010EEEE"
cols = {}
for l in re.split(r"[\r\n]", data):
    if l.startswith(" ") and P in l:
        c = l.index(P)
        cols[c] = cols.get(c, 0) + 1
# The 20 rows of the image share one column; other rows are noise.
col, n = max(cols.items(), key=lambda kv: kv[1])
if n < 20:
    raise SystemExit("the rows of the image do not line up: %r" % cols)
print(col)
PYX
}

left=$(run catppuccin:dark)
centre=$(run ember:dark)
# The card is 140 columns wide and the image 54: a centred image starts more
# than twenty columns after a left one.
[ "$centre" -gt $(( left + 20 )) ] || fail "ember starts at $centre, catppuccin at $left: not centred"

mock_stop 2
pass
