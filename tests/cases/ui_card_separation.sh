#!/bin/bash
# SPDX-License-Identifier: MIT
# A card typed after a turn stands off the answer above it by the separation
# that the stored exchange has. The rows of a live frame and of the frame after
# the next answer must agree.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
"$PYTHON" - "$SCENARIOS_DIR/ui_card_separation.json" \
    > "$TEST_DIR/held-answer.json" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as source:
    scenario = json.load(source)
scenario["steps"][1]["wait_for"] = "release-second-answer"
json.dump(scenario, sys.stdout)
PY
mock_start "$TEST_DIR/held-answer.json"
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set display/stream=true \
    --set display/screen=fullscreen \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
rows: 20
cols: 100
steps:
  - type: first question
  - wait-row: banana
    timeout: session
  - wait-screen: "\u276f"
  - type: "yellow?"
  - wait-row: "│ yellow?"
  - checkpoint: "${TEST_DIR}/live.screen"
  - touch: "${TEST_DIR}/release-second-answer"
  - wait-row: second
  - wait-screen: "\u276f"
  - checkpoint: "${TEST_DIR}/committed.screen"
PTY

if ! "$PYTHON" - "$TEST_DIR/live.screen" "$TEST_DIR/committed.screen" <<'PY'
import sys
from pathlib import Path


def gap(path, second_answer):
    lines = Path(path).read_text(encoding="utf-8").splitlines()
    rows = [line[2:].strip() for line in lines if line.startswith("R|")]
    if "banana" not in rows or "│ yellow?" not in rows:
        raise SystemExit(f"{path}: missing the first answer or second card: {rows}")
    if ("second" in rows) != second_answer:
        raise SystemExit(f"{path}: unexpected state of the second answer: {rows}")
    return rows.index("│ yellow?") - rows.index("banana")


live = gap(sys.argv[1], second_answer=False)
committed = gap(sys.argv[2], second_answer=True)
if live != committed:
    raise SystemExit(f"the card moved from the answer: live {live}, committed {committed}")
PY
then
    fail "the live card separation differs from the committed one"
fi

[ ! -e "$TEST_DIR/stream-wait-failed" ] || fail "the second answer was released late"
mock_stop 2
pass
