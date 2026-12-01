#!/bin/bash
# SPDX-License-Identifier: MIT
# An explicit --config is a layer of the invocation for as long as the process
# lives, as --set is: a change of the configuration in the session derives it
# again over the branch's, and what the file gave must still be there. (A
# worker that the project server starts has the file of its server; its
# sources come from it.)
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# A project whose branch stores no configuration yet: the first change of a
# setting stores one, and the document is derived over it from then on.
rm -rf .fyai
mkdir -p .git
run_fyai init
assert_status 0
cat >file.yaml <<YAML
mcp:
  enabled: true
  servers:
    probe:
      enabled: false
      command: "true"
YAML

# The server of the file is listed before and after the session changes a
# setting: the file alone is the invocation, and with a --set over it.
session() {
	printf '%s\n' /mcp '/config set display/tool_preview_lines 7' /mcp /exit |
		"$FYAI_BIN" --config file.yaml -b main --color off \
			--set display/markdown=false -k test-key -i "$@" \
			>"$TEST_DIR/out" 2>"$TEST_DIR/err" || true
	[ "$(grep -c '^| probe ' "$TEST_DIR/out" || true)" = 2 ]
}
session || fail "the server of --config is gone after the change: $(cat "$TEST_DIR/out") $(cat "$TEST_DIR/err")"
session --set display/stream=false ||
	fail "the server of --config is gone after the change, with a --set: $(cat "$TEST_DIR/out") $(cat "$TEST_DIR/err")"
