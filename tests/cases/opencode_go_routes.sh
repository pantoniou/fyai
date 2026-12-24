#!/bin/bash
# SPDX-License-Identifier: MIT
# OpenCode Go serves every text model through its Chat Completions, Responses,
# and Anthropic Messages paths. Each grammar keeps the Go policy: the client
# identity, the session header, and the provider credential are on both the
# direct and the isolated request.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go_routes.json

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
  - protocol: responses
    endpoint: /openai/v1/responses
    local_tools:
    - function_calling
    capabilities:
      streaming_supported: true
      function_calling_supported: true
      tool_choice_supported: true
  - protocol: messages
    endpoint: /anthropic/v1/messages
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
run_fyai config set model go-model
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
		--set display/stream=false "$@" "hello" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

run_go --set api=chat-completions
assert_status 0
assert_stdout_contains "Go chat reply."

run_go --set api=messages
assert_status 0
assert_stdout_contains "Go messages reply."

run_go --set api=responses
assert_status 0
assert_stdout_contains "Go responses reply."

FYAI_TRANSPORT_ISOLATION=$ISOLATION run_go --set api=messages
assert_status 0
assert_stdout_contains "Go messages reply."

FYAI_TRANSPORT_ISOLATION=$ISOLATION run_go --set api=responses
assert_status 0
assert_stdout_contains "Go responses reply."

assert_request 0 'r["path"] == "/openai/v1/chat/completions"'
assert_request 0 'r["auth"] == "Bearer go-secret"'
assert_request 0 'r["body"]["model"] == "go-wire"'
assert_request 0 'r["user_agent"].startswith("fyai/")'

assert_request 1 'r["path"] == "/anthropic/v1/messages"'
assert_request 1 'r["x_api_key"] == "go-secret"'
assert_request 1 'r["auth"] == ""'
assert_request 1 'r["anthropic_version"] != ""'
assert_request 1 'r["body"]["model"] == "go-wire"'
assert_request 1 'r["user_agent"].startswith("fyai/")'

assert_request 2 'r["path"] == "/openai/v1/responses"'
assert_request 2 'r["auth"] == "Bearer go-secret"'
assert_request 2 'r["body"]["model"] == "go-wire"'
assert_request 2 'r["user_agent"].startswith("fyai/")'

assert_request 3 'r["path"] == "/anthropic/v1/messages"'
assert_request 3 'r["x_api_key"] == "go-secret"'
assert_request 3 'r["auth"] == ""'
assert_request 3 'r["anthropic_version"] != ""'
assert_request 3 'r["body"]["model"] == "go-wire"'
assert_request 3 'r["user_agent"].startswith("fyai/")'

assert_request 4 'r["path"] == "/openai/v1/responses"'
assert_request 4 'r["auth"] == "Bearer go-secret"'
assert_request 4 'r["body"]["model"] == "go-wire"'
assert_request 4 'r["user_agent"].startswith("fyai/")'

# One branch keeps one conversation identity on every grammar, direct and
# isolated, and no request on the standard provider carries it.
run_fyai branch show main --output json
assert_status 0
MAIN_ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])
PY
)
for i in 0 1 2 3 4; do
	assert_request "$i" 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
done

# Streaming keeps the same headers and identity on both native paths.
run_go_stream() {
	set +e
	"$FYAI_BIN" --color off --set display/markdown=false \
		--set display/stream=true "$@" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}
run_go_stream --set api=messages "stream messages"
assert_status 0
assert_stdout_contains "Streamed Go messages answer."
run_go_stream --set api=responses "stream responses"
assert_status 0
assert_stdout_contains "Streamed Go responses answer."
assert_request 5 'r["path"] == "/anthropic/v1/messages"'
assert_request 5 'r["x_api_key"] == "go-secret"'
assert_request 5 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 5 'r["user_agent"].startswith("fyai/")'
assert_request 6 'r["path"] == "/openai/v1/responses"'
assert_request 6 'r["auth"] == "Bearer go-secret"'
assert_request 6 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 6 'r["user_agent"].startswith("fyai/")'
mock_stop 7

# The embedded catalogue selects each documented Go path.
unset OPENCODE_GO_API_KEY
mkdir -p "$TEST_DIR/embedded" "$TEST_DIR/home-embedded"
export HOME="$TEST_DIR/home-embedded"
export XDG_CONFIG_HOME="$HOME/.config" XDG_STATE_HOME="$HOME/.local/state"
cd "$TEST_DIR/embedded"
"$FYAI_BIN" init >/dev/null 2>&1 || fail "fresh init failed"
run_fyai config set model opencode-go/kimi-k3
assert_status 0
for api in chat-completions responses messages; do
	run_fyai --set "api=$api" api --output json
	assert_status 0
	"$PYTHON" - "$TEST_DIR/stdout" "$api" <<'PY' || fail "built-in Go route did not resolve for $api"
import json, sys
d = json.load(open(sys.argv[1]))
api = sys.argv[2]
paths = {
    "chat-completions": "/openai/v1/chat/completions",
    "responses": "/openai/v1/responses",
    "messages": "/anthropic/v1/messages",
}
assert d["provider"] == "opencode-go", d
assert d["model"] == "kimi-k3", d
assert d["url"] == "https://opencode.ai/inference/go" + paths[api], d
PY
done

pass
