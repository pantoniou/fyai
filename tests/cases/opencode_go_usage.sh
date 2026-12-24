#!/bin/bash
# SPDX-License-Identifier: MIT
# OpenCode Go usage is read on explicit request from its own endpoint, with
# the Go key and no conversation identity. The normalized meters keep unknown
# windows and the provider's fields, and the isolated session gets the same
# answer through the usage profile of the transport.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
export TZ=UTC
mock_start opencode_go_usage.json

cat > catalog.yaml <<EOF
models:
- name: go-model
  capabilities:
  - tool_calling
- name: other-model
  capabilities:
  - tool_calling
providers:
- name: opencode-go
  root_url: $MOCK_URL
  access_policy: opencode-go
  usage_url: $MOCK_URL/v1/usage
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
- name: otherprov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /other/v1/chat/completions
    local_tools:
    - function_calling
    capabilities:
      streaming_supported: true
      function_calling_supported: true
      tool_choice_supported: true
  models:
  - canonical_id: other-model
    provider_model_id: other-wire
EOF
run_fyai catalog import catalog.yaml
assert_status 0

export OPENCODE_GO_API_KEY=go-secret
export OTHERPROV_API_KEY=other-secret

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

run_go -m go-model auth opencode-go usage --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "usage meters are not normalized"
import json, sys
meters = json.load(open(sys.argv[1]))
assert isinstance(meters, list), meters
by_window = {m["window"]: m for m in meters}
assert set(by_window) == {"rolling", "weekly", "monthly"}, by_window
rolling = by_window["rolling"]
assert rolling["provider"] == "opencode-go", rolling
assert rolling["status"] == "ok", rolling
assert rolling["percent"] == 30, rolling
assert rolling["duration_s"] == 18000, rolling
assert rolling["resets_at"] == "2026-11-21T15:00:00.000Z", rolling
assert isinstance(rolling["observed_at"], int) and rolling["observed_at"] > 0, rolling
assert by_window["weekly"]["status"] == "rate-limited", by_window
assert by_window["weekly"]["duration_s"] == 604800, by_window
assert "duration_s" not in by_window["monthly"], by_window
PY
assert_request 0 'r["method"] == "GET"'
assert_request 0 'r["path"] == "/v1/usage"'
assert_request 0 'r["auth"] == "Bearer go-secret"'
assert_request 0 'r["x_opencode_session"] == ""'
assert_request 0 'r["user_agent"].startswith("fyai/")'

# A piped session has no terminal loop between lines; /usage still finishes
# before /exit and shows the meters directly.
set +e
"$FYAI_BIN" --color off --set display/markdown=false -m go-model -i \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" <<'EOF'
/usage
/exit
EOF
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "Usage and subscription limits"
assert_stdout_contains "rolling"
assert_request 1 'r["method"] == "GET"'
assert_request 1 'r["auth"] == "Bearer go-secret"'
assert_request 1 'r["x_opencode_session"] == ""'

# The session command follows the active model. An isolated session sends the
# request through the transport, which holds the key and sets the agent name.
export FYAI_TRANSPORT_ISOLATION=$ISOLATION
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --color off \
	--set display/markdown=false -m go-model -i <<'PTY'
rows: 40
cols: 120
steps:
  - type: "/usage"
  - wait-screen: "Usage and subscription limits"
    timeout: session
  - wait-screen: "rolling"
    timeout: session
PTY
unset FYAI_TRANSPORT_ISOLATION
cast_grep "Usage and subscription limits"
cast_grep "21 Nov 15:00 UTC"
cast_grep "rate-limited"
# The session asked once more, for its footer.
assert_request 3 'r["path"] == "/v1/usage"'
assert_request 2 'r["method"] == "GET"'
assert_request 2 'r["path"] == "/v1/usage"'
assert_request 2 'r["auth"] == "Bearer go-secret"'
assert_request 2 'r["x_opencode_session"] == ""'
assert_request 2 'r["user_agent"].startswith("fyai/")'

# A named provider is queried with its own key while another one is active.
run_go -m other-model auth opencode-go usage --output json
assert_status 0
assert_request 4 'r["path"] == "/v1/usage"'
assert_request 4 'r["auth"] == "Bearer go-secret"'
export FYAI_TRANSPORT_ISOLATION=$ISOLATION
pty_run "$TEST_DIR/pty2.out" "$FYAI_BIN" --color off \
	--set display/markdown=false -m other-model -i <<'PTY'
rows: 40
cols: 120
steps:
  - type: "/auth opencode-go usage"
  - wait-screen: "rate-limited"
    timeout: session
PTY
unset FYAI_TRANSPORT_ISOLATION
assert_request 5 'r["path"] == "/v1/usage"'
assert_request 5 'r["auth"] == "Bearer go-secret"'
mock_stop 6

# A rejected usage key is classified like an inference failure.
mock_start opencode_go_usage_error.json
cat > catalog.yaml <<EOF
models:
- name: go-model
  capabilities:
  - tool_calling
providers:
- name: opencode-go
  root_url: $MOCK_URL
  access_policy: opencode-go
  usage_url: $MOCK_URL/v1/usage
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
run_go -m go-model auth opencode-go usage --output json
assert_status_nonzero
assert_stderr_contains "OpenCode Go rejected the API key"
assert_stderr_contains "HTTP 401"
assert_stderr_contains "Invalid credential"
mock_stop 1

pass
