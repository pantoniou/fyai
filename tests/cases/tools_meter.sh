#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that read_file heads show the returned window as a label and bar,
# apply_patch heads show added and removed line counts, and history replays
# the same meters from the stored transcript.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
i=1
while [ "$i" -le 200 ]; do
	echo "line $i"
	i=$((i + 1))
done >big.txt
printf 'a\nb\n' >patched.txt
mock_start tools_meter.json

run_fyai --set display/markdown=true --set api=chat-completions --set display/stream=false --set tools=true \
	 --set api_url="$MOCK_URL/v1/chat/completions" -m mock-model "read and patch"
assert_status 0
assert_stdout_contains "Read and patched."
assert_stdout_contains "lines 41–80 of 200 ▕  ██      ▏"
assert_stdout_contains "+2 −1"
assert_file_content patched.txt "$(printf 'a\nc\nd')"
mock_stop 2

run_fyai history
assert_status 0
assert_stdout_contains "lines 41–80 of 200 ▕  ██      ▏"
assert_stdout_contains "+2 −1"
pass
