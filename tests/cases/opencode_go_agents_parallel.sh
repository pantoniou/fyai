#!/bin/bash
# SPDX-License-Identifier: MIT
# Two sub-agents started together share the provider profile but not a
# conversation identity: each branch's Go requests carry its own ID, and the
# parent keeps its own across the tool round trip.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go_agents_parallel.json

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
set +e
"$FYAI_BIN" --color off --set display/markdown=false \
	--set display/stream=false --set tools=true -m go-model \
	"delegate both" \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "Both Go sub-agents reported."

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
read_id main/agent:alpha
ALPHA_ID=$ID
read_id main/agent:beta
BETA_ID=$ID

"$PYTHON" - "$TEST_DIR/requests.jsonl" "$MAIN_ID" "$ALPHA_ID" "$BETA_ID" <<'PY' || fail "Go sub-agent identities crossed"
import json, sys
path, main_id, alpha_id, beta_id = sys.argv[1:]
requests = [json.loads(line) for line in open(path)]
assert len(requests) == 4, len(requests)
seen = set()
parent = 0
for r in requests:
    assert r["auth"] == "Bearer go-secret", r["auth"]
    assert r["user_agent"].startswith("fyai/"), r["user_agent"]
    last = r["body"]["messages"][-1]
    role = last.get("role")
    content = last.get("content")
    text = content if isinstance(content, str) else json.dumps(content)
    if role == "tool":
        assert r["x_opencode_session"] == main_id, r
        parent += 1
    elif role == "user" and "delegate both" in text:
        assert r["x_opencode_session"] == main_id, r
        parent += 1
    elif role == "user" and "TASK-ALPHA-GO" in text:
        assert r["x_opencode_session"] == alpha_id, r
        seen.add("alpha")
    elif role == "user" and "TASK-BETA-GO" in text:
        assert r["x_opencode_session"] == beta_id, r
        seen.add("beta")
    else:
        raise AssertionError(r)
assert parent == 2, parent
assert seen == {"alpha", "beta"}, seen
assert len({main_id, alpha_id, beta_id}) == 3
PY

mock_stop 4
pass
