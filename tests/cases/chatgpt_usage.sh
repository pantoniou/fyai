#!/bin/bash
# SPDX-License-Identifier: MIT
# The limits of a ChatGPT subscription come from the Codex CLI. They count only
# for the account of fyai; else /usage shows what fyai recorded. The footer of
# a session shows them unasked, and no model request is made.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
export FYAI_AUTH_STORAGE=file
unset OPENAI_API_KEY
mkdir -p "$XDG_STATE_HOME/fyai" "$TEST_DIR/bin"
chmod 700 "$XDG_STATE_HOME/fyai"
"$PYTHON" - "$XDG_STATE_HOME/fyai/auth.json" <<'PY'
import base64, json, os, sys, time
def enc(value):
    return base64.urlsafe_b64encode(json.dumps(value).encode()).rstrip(b"=").decode()
jwt = ".".join((enc({"alg": "none"}), enc({"email": "user@example.com",
    "exp": int(time.time()) + 3600}), enc("signature")))
with open(sys.argv[1], "w") as f:
    json.dump({"type": "chatgpt", "client_id": "oaiapp_test",
        "ext_agent_host_id": "urn:uuid:00000000-0000-4000-8000-000000000000",
        "subject": "account-test", "email": "user@example.com",
        "scope": "openid resource.invoke chatgpt.tokens.use.direct",
        "access_token": "secret-access", "refresh_token": "secret-refresh",
        "id_token": jwt, "expires_at": int(time.time()) + 3600}, f)
os.chmod(sys.argv[1], 0o600)
PY

printf '#!/bin/sh\nexec %s %s %s %s "$@"\n' "$(command -v "$PYTHON")" \
	"$TESTS_DIR/fake_codex.py" "$TEST_DIR/codex.log" \
	"$TEST_DIR/codex.json" >"$TEST_DIR/bin/codex"
chmod +x "$TEST_DIR/bin/codex"
export PATH="$TEST_DIR/bin:$PATH"

codex_state() {
	cat >"$TEST_DIR/codex.json" <<EOF
{"email": "$1", "limits": {"rateLimits": {"limitId": "codex", "planType": "plus",
 "primary": {"usedPercent": 7, "windowDurationMins": 300, "resetsAt": 4070966400},
 "secondary": {"usedPercent": 21, "windowDurationMins": 7200, "resetsAt": 4071009600}}}}
EOF
}

export TZ=UTC
codex_state User@Example.com
run_fyai auth openai usage
assert_status 0
assert_stdout_contains "| 5h "
assert_stdout_contains "| 5d "
assert_stdout_contains "01 Jan 16:00"
[ "$(grep -c rateLimits "$TEST_DIR/codex.log")" = 1 ] || fail "Codex was not asked once"

codex_state other@example.com
run_fyai auth openai usage
assert_status 0
assert_stdout_not_contains "| 5d "
assert_stdout_contains "chatgpt.com/settings/usage"

echo '{"email": "user@example.com"}' >"$TEST_DIR/codex.json"
run_fyai auth openai usage
assert_status 0
assert_stdout_contains "chatgpt.com/settings/usage"

codex_state user@example.com
# Under credential isolation the transport asks Codex: the footer is the same.
asked=$(grep -c rateLimits "$TEST_DIR/codex.log")
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --color off --set display/markdown=true \
	--set auth=chatgpt -m openai/gpt-5.4-mini -i <<'PTY'
rows: 30
cols: 140
steps:
  - wait-screen: "chatgpt plus 5h 7% 5d 21%"
    timeout: session
  - type: "/exit"
PTY
[ "$(grep -c rateLimits "$TEST_DIR/codex.log")" -gt "$asked" ] ||
	fail "Codex was not asked for the footer"
pass
