#!/bin/bash
# SPDX-License-Identifier: MIT
# A sub-agent is a branch of its own, so its Go requests carry its own
# conversation identity. The parent and the sub-agent do not share an ID, a
# resumed sub-agent keeps its ID, and an isolated sub-agent keeps the same
# ownership rules.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go_agents.json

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
		--set display/stream=false --set tools=true "$@" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

run_go -m go-model "delegate go work"
assert_status 0
assert_stdout_contains "Parent done."

set +e
"$FYAI_BIN" --color off --branch main/agent:worker -m go-model \
	--set display/markdown=false --set display/stream=false \
	--set tools=true "follow up" \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "Worker follow up."

run_fyai branch create iso main
assert_status 0
run_fyai checkout iso
assert_status 0
FYAI_TRANSPORT_ISOLATION=$ISOLATION run_go -m go-model "delegate go work"
assert_status 0
assert_stdout_contains "Parent done."

read_id() {
	run_fyai branch show "$1" --output json
	assert_status 0
	ID=$("$PYTHON" - "$TEST_DIR/stdout" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["conversation_id"])
PY
	)
}
read_id main
MAIN_ID=$ID
read_id main/agent:worker
WORKER_ID=$ID
read_id iso
ISO_ID=$ID
read_id iso/agent:worker
ISO_WORKER_ID=$ID

if ! "$PYTHON" - "$MAIN_ID" "$WORKER_ID" "$ISO_ID" "$ISO_WORKER_ID" <<'PY'
import sys
assert len(set(sys.argv[1:])) == 4, sys.argv[1:]
PY
then
	fail "branches share a conversation identity"
fi

assert_request 0 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 1 'r["x_opencode_session"] == "'"$WORKER_ID"'"'
assert_request 2 'r["x_opencode_session"] == "'"$MAIN_ID"'"'
assert_request 3 'r["x_opencode_session"] == "'"$WORKER_ID"'"'
assert_request 4 'r["x_opencode_session"] == "'"$ISO_ID"'"'
assert_request 5 'r["x_opencode_session"] == "'"$ISO_WORKER_ID"'"'
assert_request 6 'r["x_opencode_session"] == "'"$ISO_ID"'"'
for i in 0 1 2 3 4 5 6; do
	assert_request "$i" 'r["path"] == "/openai/v1/chat/completions"'
	assert_request "$i" 'r["auth"] == "Bearer go-secret"'
	assert_request "$i" 'r["user_agent"].startswith("fyai/")'
done
mock_stop 7

assert_stdout_not_contains "go-secret"
assert_stderr_not_contains "go-secret"
pass
