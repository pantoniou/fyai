#!/bin/bash
# SPDX-License-Identifier: MIT
# OpenCode Go failures keep the provider's reason and classify the condition:
# authentication, entitlement, request identity, exhaustion, and transient
# throttling are told apart. Only the transient failure is retried, and the
# same conversation identity is sent on every attempt.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go_errors.json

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

run_go() {
	set +e
	"$FYAI_BIN" --color off --set display/markdown=false \
		--set retry/max_attempts=4 \
		--set retry/initial_delay_ms=1 --set retry/max_delay_ms=10 \
		"$@" -m go-model "hello" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

# An invalid key is reported, not repeated, in both response paths.
run_go --set display/stream=true
assert_status_nonzero
assert_stderr_contains "OpenCode Go rejected the API key"
assert_stderr_contains "HTTP 401"
assert_stderr_contains "Invalid credential"

run_go --set display/stream=false
assert_status_nonzero
assert_stderr_contains "OpenCode Go rejected the API key"
assert_stderr_contains "HTTP 401"
assert_stderr_contains "Invalid credential"

# A valid key without Go entitlement says so.
run_go --set display/stream=true
assert_status_nonzero
assert_stderr_contains "OpenCode Go is not enabled for this API key"
assert_stderr_contains "HTTP 403"
assert_stderr_contains "OpenCode Go subscription required."

# A rejected session header names the header and the request identity.
run_go --set display/stream=false
assert_status_nonzero
assert_stderr_contains "OpenCode Go rejected the request identity"
assert_stderr_contains "x-opencode-session"
assert_stderr_contains "HTTP 400"
assert_stderr_contains "Request is missing x-opencode-session"

# A spent allowance is not retried. A retry would consume the next step and
# turn this run into a success, so its nonzero status proves the decision.
run_go --set display/stream=true
assert_status_nonzero
assert_stderr_contains "OpenCode Go included usage limit reached"
assert_stderr_contains "You exceeded your current quota"
! grep -q "retrying in" "$TEST_DIR/stderr" || fail "exhausted quota was retried"

# A transient throttle is retried and succeeds on the second attempt.
run_go --set display/stream=true
assert_status 0
assert_stdout_contains "served after retry"
assert_stderr_contains "retrying in"
assert_stderr_contains "Rate limit reached"
mock_stop 7

# Every retry belongs to the same logical conversation.
run_fyai branch show main --output json
assert_status 0
MAIN_ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])
PY
)
assert_request 5 'r["path"] == "/openai/v1/chat/completions"'
assert_request 5 'r["auth"] == "Bearer go-secret"'
assert_request 5 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 5 'r["user_agent"].startswith("fyai/")'
assert_request 6 'r["x_opencode_session"] == "'"$MAIN_ID"'"'

pass
