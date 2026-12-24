#!/bin/bash
# SPDX-License-Identifier: MIT
# A logout keeps the client registration and drops the tokens. Such a record
# is no login: auto mode goes on to the API key, and auth=chatgpt says that
# nobody is logged in. Only a record with a token that lacks the plan scope
# asks for a new login.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
picked=$(catalog_pick anthropic --renamed) || fail "no model to test with"
read -r model wire <<<"$picked"
unset OPENAI_API_KEY
export FYAI_AUTH_STORAGE=file
store="$XDG_STATE_HOME/fyai"
mkdir -p "$store"
chmod 700 "$store"

# No key at all: run_fyai gives one. Each run stops in setup, before a
# request: there is no key and no usable login.
run_nokey() {
	set +e
	"$FYAI_BIN" --color off "$@" >"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" \
		</dev/null
	FYAI_STATUS=$?
	set -e
}

write_record() {
	printf '%s\n' "$1" > "$store/auth.json"
	chmod 600 "$store/auth.json"
}

write_record '{"client_id": "oaiapp_test", "registrations": {}}'
run_nokey -m gpt-5.4-mini "hello"
assert_status_nonzero
assert_stderr_contains 'no API key'
assert_stderr_not_contains 'does not authorize'

run_nokey --set auth=chatgpt -m gpt-5.4-mini "hello"
assert_status_nonzero
assert_stderr_contains 'not logged in'

write_record '{"client_id": "oaiapp_test", "access_token": "a", "refresh_token": "r", "id_token": "i", "scope": "openid"}'
run_nokey --set auth=chatgpt -m gpt-5.4-mini "hello"
assert_status_nonzero
if [ "${FYAI_TEST_TRANSPORT:-}" = level-b ]; then
	assert_stderr_contains 'not logged in'
else
	assert_stderr_contains 'does not authorize ChatGPT plan usage'
fi

# A switch to an openai model in the middle of a run, here to the model of a
# decider, takes the stored login: it must not ask for an API key. A proxy
# that nobody serves ends the request on this host.
if [ "${FYAI_TEST_TRANSPORT:-}" != level-b ]; then
	write_record '{"client_id": "oaiapp_test", "ext_agent_host_id": "urn:uuid:00000000-0000-4000-8000-000000000000", "subject": "s", "access_token": "a", "refresh_token": "r", "id_token": "i", "scope": "openid resource.invoke chatgpt.tokens.use.direct", "expires_at": 4102444800}'
	run_nokey config set decisions/t '{model: openai/gpt-5.4-mini,
		options: {yes: {description: affirmative, schema: {type: object}},
			  no: {description: negative, schema: {type: object}}}}'
	assert_status 0
	ANTHROPIC_API_KEY=test https_proxy=http://127.0.0.1:1 no_proxy= NO_PROXY= \
		run_nokey --set retry/max_attempts=1 \
		-m "anthropic/$model" decide t --input '"hello"'
	cat "$TEST_DIR/stdout" "$TEST_DIR/stderr" > "$TEST_DIR/switch"
	grep -q '127.0.0.1\|connect' "$TEST_DIR/switch" ||
		fail "the switched model did not send a request"
	! grep -q 'no API key' "$TEST_DIR/switch" ||
		fail "the switch to openai asked for an API key"
fi

# An interactive session with the same signed-out state reaches the footer.
write_record '{"client_id": "oaiapp_test", "registrations": {}}'
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --set display/markdown=true \
	--set auth=chatgpt -m gpt-5.4-mini -i <<'PTY' || fail "signed-out session"
cols: 100
rows: 28
exit: {status: 0}
steps:
  - wait-screen: "openai (no credentials)"
  - type: "hello"
  - wait-screen: "no API key or ChatGPT login"
  - type: "/exit"
PTY

# A provider with an API key can be selected in the same kind of session.
ANTHROPIC_API_KEY=test pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" \
	--set display/markdown=true --set auth=auto -m gpt-5.4-mini -i \
	<<PTY || fail "provider switch"
cols: 100
rows: 28
exit: {status: 0}
steps:
  - wait-screen: "openai (no credentials)"
  - type: "/model anthropic/$model"
  - wait-screen: "$wire · anthropic"
  - type: "/exit"
PTY

pass
