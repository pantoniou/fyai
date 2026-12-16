#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify `reveal` and `env` of a sandbox layer: a denied directory with a
# revealed file shows that file alone and read-only, and a tool keeps only the
# variables that a layer names. Without the layer the directory stays hidden.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"

# The project must not lie below a path that dev replaces with a tmpfs.
FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unshare -Urnm true 2>/dev/null || exit 77

mkdir vault
printf private >vault/key
printf public >vault/known
export FYAI_TEST_SOCK="$TEST_DIR/vault/agent"
printf agent >"$FYAI_TEST_SOCK"

cat >"$TEST_DIR/reveal.yaml" <<YAML
sandbox_profiles:
  t: {extends: dev, deny: ["$TEST_DIR/vault"]}
sandbox_layers:
  keep:
    env: [FYAI_TEST_SOCK]
    reveal: ["$TEST_DIR/vault/known", \$FYAI_TEST_SOCK, "$TEST_DIR/vault/absent"]
YAML
printf '%s\nsandbox_layer: [keep]\n' "$(cat "$TEST_DIR/reveal.yaml")" >"$TEST_DIR/layer.yaml"

enter() {
	run_fyai --config "$TEST_DIR/$1.yaml" sandbox enter --profile t sh -c "$2"
}

enter reveal 'cat vault/known; echo "[${FYAI_TEST_SOCK-unset}]"'
assert_stdout_not_contains public
assert_stdout_contains '[unset]'

enter layer 'ls vault'
assert_status 0
assert_stdout_contains known
assert_stdout_contains agent
assert_stdout_not_contains key
assert_stdout_not_contains absent

enter layer 'cat vault/known; echo "[$FYAI_TEST_SOCK]"'
assert_status 0
assert_stdout_contains public
assert_stdout_contains "[$FYAI_TEST_SOCK]"

enter layer 'echo changed >vault/known'
assert_status_nonzero
[ "$(cat vault/known)" = public ] || fail 'a revealed file was writable'
[ "$(cat vault/key)" = private ] || fail 'the hidden file changed'

pass
