#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify a bind mount whose source a private tmpfs hides. The holder of an
# exchange mounts the tmpfs before a tool makes its binds, so the source must be
# held before the cover. A mount that is left out, for a target that does not
# exist or a source that is denied, shows nothing of its source.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

# The project must not lie below a path that dev replaces with a tmpfs.
FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unshare -Urnm true 2>/dev/null || exit 77

host="$(mktemp -d /tmp/fyai-mount-source-XXXXXX)"
fyai_test_on_exit "rm -rf '$host'"
mkdir out
printf unmounted >out/target

# enter SCOPE MODE TARGET DENY COMMAND
enter() {
	cat >"$TEST_DIR/mount.yaml" <<YAML
sandbox_scope: $1
sandbox_layers:
  m:
    deny: [$4]
    allow: [{path: "$TEST_DIR/out", mode: rw}]
    mounts: [{kind: bind, mode: $2, source: "$host/data", target: "$3"}]
sandbox_layer: [m]
YAML
	printf from-the-source >"$host/data"
	run_fyai --config "$TEST_DIR/mount.yaml" sandbox enter --profile dev sh -c "$5"
}

for scope in call exchange; do
	enter "$scope" ro "$TEST_DIR/out/target" '' 'cat out/target'
	assert_status 0
	assert_stdout_contains from-the-source

	enter "$scope" ro "$TEST_DIR/out/target" '' 'echo changed >out/target'
	assert_status_nonzero
	[ "$(cat "$host/data")" = from-the-source ] || fail "$scope: a read-only bind was writable"

	enter "$scope" rw "$TEST_DIR/out/target" '' 'echo changed >out/target'
	assert_status 0
	[ "$(cat "$host/data")" = changed ] || fail "$scope: a read-write bind did not reach its source"

	enter "$scope" ro "$TEST_DIR/out/absent" '' "cat '$host/data' || echo hidden"
	assert_stdout_contains hidden
	assert_stdout_not_contains from-the-source

	enter "$scope" ro "$TEST_DIR/out/target" "\"$host/data\"" "cat out/target '$host/data' || true"
	assert_stdout_not_contains from-the-source
done
[ "$(cat out/target)" = unmounted ] || fail 'the target changed on the host'

pass
