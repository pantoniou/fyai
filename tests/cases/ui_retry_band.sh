#!/bin/bash
# SPDX-License-Identifier: MIT
# A retry is a step of the running turn, not loose commentary. In the terminal
# it must be drawn as a marked work band like the tool work beside it, and it
# must be repainted for each attempt rather than adding a line each time.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start ui_retry_band.json

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --theme dark \
    --set display/markdown=true --set api=responses \
    --set retry/max_attempts=4 \
    --set retry/initial_delay_ms=1200 --set retry/max_delay_ms=1200 \
    --set "api_url=$MOCK_URL/v1/responses" -m mock-model -i <<'PTY'
steps:
  - type: hello
  - wait-screen: "retrying in"
    timeout: session
  - wait-screen: recovered
    timeout: session
PTY

# The band carries the mark and the title the producer opened it with, and
# says what it waits for. The mark blinks twice a second, so a delay of more
# than that shows it lit.
cast_grep "● provider"
cast_grep "retrying in"

mock_stop 3
pass
