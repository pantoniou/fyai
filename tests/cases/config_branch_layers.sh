#!/bin/bash
# SPDX-License-Identifier: MIT
# A session that moves to another branch (/checkout, /jump) takes the stored
# configuration of that branch and nothing of the old one: a change of a
# setting before the move derives the document over the old branch's, and
# that merged document must not be a base of the new branch. What --config
# and --set gave for this run stays over it. A branch made from another one
# (a conversation from the template) has the configuration of its source.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
# A project whose branch stores no configuration yet (see config_file_layer).
rm -rf .fyai
mkdir -p .git
run_fyai init
assert_status 0
run_fyai branch create one
assert_status 0
run_fyai branch create two
assert_status 0
# one: a value that two sets otherwise, a key only one has, a server only one
# has. two: its own value, and a key only two has.
run_fyai -b one config set temperature 0.25
assert_status 0
run_fyai -b one config set display/tool_preview_lines 11
assert_status 0
run_fyai -b one config set mcp/servers/only_one '{enabled: false, command: "true"}'
assert_status 0
run_fyai -b two config set temperature 0.75
assert_status 0
run_fyai -b two config set display/thinking_lines 5
assert_status 0
cat >file.yaml <<YAML
max_tokens: 321
YAML

effective() {	# effective() COMMANDS...: the session's output
	printf '%s\n' "$@" /exit |
		"$FYAI_BIN" --config file.yaml -b one --color off -m mock-model \
			--set top_p=0.5 -k test-key -i \
			>"$TEST_DIR/out" 2>"$TEST_DIR/err" || true
}
want() {	# want() TEXT WHY: TEXT is in the last effective config
	grep -q -- "$1" "$TEST_DIR/eff" || fail "$2: no '$1' in: $(cat "$TEST_DIR/eff")"
}
absent() {
	! grep -q -- "$1" "$TEST_DIR/eff" || fail "$2: '$1' in: $(cat "$TEST_DIR/eff")"
}
# The part of the output after the last "switched to branch": the config of
# the branch that the session moved to.
tail_after() {
	awk -v pat="$1" '$0 ~ pat { buf = ""; next } { buf = buf $0 "\n" } END { printf "%s", buf }' \
		"$TEST_DIR/out" >"$TEST_DIR/eff"
}

# The control: without a move the session shows one's configuration, so the
# absences below mean something.
effective '/config effective'
cp "$TEST_DIR/out" "$TEST_DIR/eff"
want 'temperature: 0.25' "the control does not show one's value"
want 'tool_preview_lines: 11' "the control does not show the key of one"
want 'only_one' "the control does not show the server of one"

# Start on one, change a setting (a derive), move to two.
effective '/config set display/stream false' '/checkout two' '/config effective'
tail_after 'switched to branch two'
want 'temperature: 0.75' "two's value is not in force after the move"
want 'thinking_lines: 5' "the key of two is missing"
absent 'tool_preview_lines: 11' "the key that only one has stays after the move"
absent 'only_one' "the server that only one has stays after the move"
want 'max_tokens: 321' "the --config layer is gone after the move"
want 'top_p: 0.5' "the --set layer is gone after the move"

# And back: one's values are in force and two's key is gone.
effective '/config set display/stream false' '/checkout two' \
	'/config set display/stream true' '/checkout one' '/config effective'
tail_after 'switched to branch one'
want 'temperature: 0.25' "one's value is not in force after the move back"
want 'tool_preview_lines: 11' "the key of one is missing after the move back"
absent 'thinking_lines: 5' "the key that only two has stays after the move back"
want 'max_tokens: 321' "the --config layer is gone after the move back"
pass
