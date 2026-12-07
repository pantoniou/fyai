#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that a live band displays the call title (using initial scalar
# arguments) and accumulated byte count while the model streams tool-call
# arguments, then closes once the call completes and executes. Hold the stream
# after reasoning and again mid-arguments across chat-completions, responses,
# a shell call writing via a here-document, and a second call in the same turn,
# verifying that preceding reasoning stays above the band.
set -eu
. "$(dirname "$0")/../harness.sh"

run_intake() {
	local api=$1 path=$2 marker=$3 scenario=$4 tool=$5 steps=${6:-2}

	fyai_test_setup
	mock_start "ui_tool_intake_$scenario.json"
	export MARKER="$TEST_DIR/$marker" TOOL="$tool" REASONED="$TEST_DIR/reasoned"
	pty_run "$TEST_DIR/pty.out" \
	    "$FYAI_BIN" -k test-key --theme dark \
	    --set display/markdown=true --set display/stream=true \
	    --set api="$api" --set "api_url=$MOCK_URL/v1/$path" \
	    -m mock-model -i <<'PTY'
cols: 100
steps:
  - type: write it
  - wait-screen: "Plan the file before the call."
    timeout: session
  - touch: "${REASONED}"
  - wait-screen: "${TOOL} ⋯  3 KiB"
    timeout: session
  - checkpoint: intake.screen
  - touch: "${MARKER}"
  - wait-screen: "Written."
    timeout: session
  - wait-gone: "${TOOL} ⋯"
    timeout: session
PTY
	"$PYTHON" - "$TEST_DIR/intake.screen" "$tool" <<'PYEOF' || fail "$scenario: the band is not after the reasoning"
import sys
text = [l[2:].strip() for l in open(sys.argv[1]) if l.startswith("R|")]
reasoning = next(i for i, r in enumerate(text) if "Plan the file before the call." in r)
band = next(i for i, r in enumerate(text) if sys.argv[2] + " ⋯  3 KiB" in r)
assert reasoning < band, (reasoning, band, text)
PYEOF
	[ "$(wc -c <out.txt)" -eq 3000 ] || fail "$scenario: the call did not write the file"
	[ ! -e "$TEST_DIR/stream-wait-failed" ] || fail "$scenario: a hold of the stream timed out"
	mock_stop "$steps"
}

run_intake chat-completions chat/completions release-chat chat "write out.txt"
run_intake responses responses release-responses responses "write out.txt"
run_intake chat-completions chat/completions release-shell shell "shell [Write out.txt]"
run_intake chat-completions chat/completions release-second second "write out.txt" 3
run_intake responses responses release-rsecond rsecond "write out.txt" 3
pass
