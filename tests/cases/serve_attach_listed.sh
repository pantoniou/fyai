#!/bin/bash
# SPDX-License-Identifier: MIT
# Which names attach as event sources: the names that the `sources` key lists,
# the entries of mcp/servers with `attach: true` that name a source (the old
# way, still accepted), and, where sources_attach is `any`, every other name.
# A name that is not listed is refused with a reason, as is an entry with
# attach: false and the name of a server that fyai starts.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_lines_conversation.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1) ||
	fail "cannot make the project"

serve() {
	(cd a && "$FYAI_BIN" --config "$TEST_DIR/$1.yaml" -b owner serve --daemon \
		>"$TEST_DIR/serve.out" 2>&1) ||
		fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
}
names() {
	"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_names.py" \
		"$TEST_DIR/a/.fyai/unix/remote.sock" "$@" 2>&1
}
fyai_test_on_exit '(cd "$TEST_DIR/a" && "$FYAI_BIN" serve stop >/dev/null 2>&1) || true'

# Listed names attach: an entry of `sources`, the old entry of mcp/servers.
# An unlisted name, an entry that says attach: false and the name of a server
# that fyai starts are refused.
cat >"$TEST_DIR/listed.yaml" <<YAML
sources:
  gen:
    trust: anyone
  off:
    attach: false
mcp:
  enabled: true
  servers:
    legacy:
      attach: true
    started:
      enabled: false
      command: "true"
YAML
serve listed
out=$(names gen legacy other off started)
echo "$out" >"$TEST_DIR/names.out"
grep -qx 'gen ok' <<<"$out" || fail "a listed name is refused: $out"
grep -qx 'legacy ok' <<<"$out" || fail "the old entry of mcp/servers is refused: $out"
grep -q '^other refused: .*not listed in `sources`' <<<"$out" ||
	fail "an unlisted name is not refused for that reason: $out"
grep -q '^off refused: .*attach: false' <<<"$out" ||
	fail "an entry with attach: false is not refused: $out"
grep -q '^started refused: .*configured server' <<<"$out" ||
	fail "the name of a started server is not refused: $out"
(cd a && "$FYAI_BIN" serve stop >/dev/null 2>&1)

# With sources_attach: any every name attaches, but a name that fyai starts
# a server for, or that attach: false closes, stays refused.
cat >"$TEST_DIR/any.yaml" <<YAML
sources_attach: any
sources:
  off:
    attach: false
YAML
serve any
out=$(names other third off)
grep -qx 'other ok' <<<"$out" || fail "sources_attach: any refuses an unlisted name: $out"
grep -qx 'third ok' <<<"$out" || fail "sources_attach: any refuses a name: $out"
grep -q '^off refused: .*attach: false' <<<"$out" ||
	fail "sources_attach: any opens a name that is listed with attach: false: $out"
