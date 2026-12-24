#!/bin/bash
# SPDX-License-Identifier: MIT
# OpenCode Go requests use their own key and a conversation ID that follows
# the branch, including through the credential transport.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go.json

cat > catalog.yaml <<EOF
models:
- name: go-model
  capabilities:
  - tool_calling
providers:
- name: opencode-go
  root_url: $MOCK_URL
  access_policy: opencode-go
  endpoints:
  - protocol: chat_completions
    endpoint: /openai/v1/chat/completions
    local_tools:
    - function_calling
    capabilities:
      streaming_supported: true
      function_calling_supported: true
      tool_choice_supported: true
  models:
  - canonical_id: go-model
    provider_model_id: go-wire
EOF
run_fyai catalog import catalog.yaml
assert_status 0

export OPENCODE_GO_API_KEY=go-secret

# The transport needs Linux; an empty level leaves the run direct elsewhere.
case "$(uname -s)" in
Linux) ISOLATION=level-b ;;
*) ISOLATION= ;;
esac

run_go() {
	set +e
	"$FYAI_BIN" --color off --set display/markdown=false \
		--set display/stream=false "$@" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

run_go -m go-model "first"
assert_status 0
run_go -m go-model "second"
assert_status 0

run_fyai branch show main --output json
assert_status 0
MAIN_ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])
PY
)
assert_request 0 'r["path"] == "/openai/v1/chat/completions"'
assert_request 0 'r["auth"] == "Bearer go-secret"'
assert_request 0 'r["body"]["model"] == "go-wire"'
assert_request 0 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 0 'r["user_agent"].startswith("fyai/")'
assert_request 1 'r["x_opencode_session"] == "'"$MAIN_ID"'"'

run_fyai branch create fork main
assert_status 0
run_fyai checkout fork
assert_status 0
run_go -m go-model "fork"
assert_status 0
assert_request 2 'r["x_opencode_session"] != "'"$MAIN_ID"'"'
assert_request 2 'len(r["x_opencode_session"]) == 32'

FYAI_TRANSPORT_ISOLATION=$ISOLATION run_go -m go-model "isolated"
assert_status 0
assert_request 3 'r["auth"] == "Bearer go-secret"'
assert_request 3 'r["user_agent"].startswith("fyai/")'
assert_request 3 'r["x_opencode_session"] != "'"$MAIN_ID"'"'

run_fyai branch show fork --output json
assert_status 0
FORK_ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])
PY
)
assert_request 3 'r["x_opencode_session"] == "'"$FORK_ID"'"'

# A session that clears or rewinds the conversation sends the new identity.
branch_id() {
	run_fyai branch show fork --output json
	assert_status 0
	"$PYTHON" -c 'import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])' "$TEST_DIR/stdout"
}

session() {
	set +e
	printf '%s\n' "$@" /exit | FYAI_TRANSPORT_ISOLATION=$LEVEL "$FYAI_BIN" \
		--color off --set display/markdown=false \
		--set display/stream=false -m go-model --branch fork -i \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr"
	FYAI_STATUS=$?
	set -e
	assert_status 0
}

LEVEL=
session "before clear" /clear "after clear"
assert_request 5 'r["x_opencode_session"] == "'"$(branch_id)"'"'
assert_request 4 'r["x_opencode_session"] == "'"$FORK_ID"'"'
assert_request 5 'r["x_opencode_session"] != "'"$FORK_ID"'"'

LEVEL=$ISOLATION
CLEARED_ID=$(branch_id)
session "before reset" "/reset HEAD" "after reset"
assert_request 6 'r["x_opencode_session"] == "'"$CLEARED_ID"'"'
assert_request 7 'r["x_opencode_session"] == "'"$(branch_id)"'"'
assert_request 7 'r["x_opencode_session"] != "'"$CLEARED_ID"'"'
mock_stop 8

# A Zen key does not authenticate Go.
unset OPENCODE_GO_API_KEY
OPENCODE_API_KEY=zen-secret run_go -m go-model "wrong key"
assert_status 1
assert_stderr_contains "no API key"
assert_stderr_contains "OPENCODE_GO_API_KEY"
assert_stderr_contains "api-key/opencode-go"

# The embedded catalogue exposes Go independently of Zen.
unset OPENCODE_GO_API_KEY
mkdir -p "$TEST_DIR/embedded" "$TEST_DIR/home-embedded"
export HOME="$TEST_DIR/home-embedded"
export XDG_CONFIG_HOME="$HOME/.config" XDG_STATE_HOME="$HOME/.local/state"
cd "$TEST_DIR/embedded"
"$FYAI_BIN" init >/dev/null 2>&1 || fail "fresh init failed"
run_fyai config set model opencode-go/kimi-k3
assert_status 0
run_fyai --set api=chat-completions api --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "built-in Go route did not resolve"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["provider"] == "opencode-go", d
assert d["model"] == "kimi-k3", d
assert d["url"] == "https://opencode.ai/inference/go/openai/v1/chat/completions", d
PY

pass
