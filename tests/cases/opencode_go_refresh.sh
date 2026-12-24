#!/bin/bash
# SPDX-License-Identifier: MIT
# The Go model list is public: catalog refresh fetches it without a
# credential, reconciles canonical models, adds new ones, keeps the reviewed
# provider policy and endpoints, and leaves the catalogue alone on failure.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start opencode_go_models.json

cat > catalog.yaml <<EOF
models:
- name: deepseek-v4.1-flash
  display_name: Existing DeepSeek
  context_window: 1048576
  max_output_tokens: 393216
  capabilities:
  - tool_calling
- name: claude-haiku-5.5
  display_name: Existing Claude Haiku
  context_window: 1000000
  max_output_tokens: 128000
  capabilities:
  - tool_calling
- name: go-model
  capabilities:
  - tool_calling
providers:
- name: opencode-go
  root_url: $MOCK_URL
  access_policy: opencode-go
  usage_url: $MOCK_URL/v1/usage
  models_url: $MOCK_URL/v1/models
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
run_fyai config set model opencode-go/go-model
assert_status 0
unset OPENCODE_GO_API_KEY OPENCODE_API_KEY OPENAI_API_KEY

# The CLI verb resolves the selected provider when none is named.
run_fyai catalog refresh --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" "$MOCK_URL" <<'PY' || fail "unexpected refresh result"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["provider"] == "opencode-go", d
assert d["url"] == sys.argv[2] + "/v1/models", d
assert d["models"] == 4, d
assert d["added"] == 1, d
PY
assert_request 0 'r["method"] == "GET"'
assert_request 0 'r["path"] == "/v1/models"'
assert_request 0 'r["auth"] == ""'
assert_request 0 'r["x_opencode_session"] == ""'
assert_request 0 'r["user_agent"].startswith("fyai/")'

# The refreshed provider keeps its reviewed policy and paths, and has the
# supported chat offerings only.
run_fyai catalog get providers/opencode-go --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "refreshed provider is wrong"
import json, sys
p = json.load(open(sys.argv[1]))
assert p["access_policy"] == "opencode-go", p
assert p["models_url"].endswith("/v1/models"), p
assert len(p["endpoints"]) == 3, p
assert len(p["models"]) == 4, p
ids = [m["provider_model_id"] for m in p["models"]]
assert ids == ["deepseek-v4.1-flash", "deepseek-v4.1-flash-fast",
               "claude-haiku-5-5", "new-model"], ids
assert p["models"][1]["canonical_id"] == "deepseek-v4.1-flash", p
assert p["models"][1]["pricing"]["input"] == 0.3, p
assert p["models"][2]["canonical_id"] == "claude-haiku-5.5", p
assert p["models"][2]["pricing"]["extra"]["cache_write"] == 0.125, p
assert p["models"][3]["canonical_id"] == "new-model-2026", p
assert p["models"][3]["pricing"]["extra"]["cache_write"] == 0.25, p
assert p["models"][3]["pricing"]["extra"]["cache_write_30m"] == 0.25, p
assert p["models"][3]["pricing"]["extra"]["cache_write_12h"] == 0.5, p
PY

run_fyai catalog get models/deepseek-v4.1-flash --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "existing model was replaced"
import json, sys
m = json.load(open(sys.argv[1]))
assert m["display_name"] == "Existing DeepSeek", m
PY

run_fyai catalog get models/new-model-2026 --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "new model was not described"
import json, sys
m = json.load(open(sys.argv[1]))
assert m["display_name"] == "New Model", m
assert m["context_window"] == 131072, m
assert m["max_output_tokens"] == 32768, m
assert m["open_source"] is False, m
assert m["introduced"] == "2026-12-20", m
assert m["updated"] == "2026-12-21", m
assert m["modalities"] == ["text", "image", "audio", "pdf"], m
assert set(m["capabilities"]) == {
    "tool_calling", "structured_outputs", "reasoning", "reasoning_effort",
}, m
PY

# A new Go model resolves through the refreshed offering.
run_fyai -m opencode-go/new-model api --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" "$MOCK_URL" <<'PY' || fail "new Go model does not resolve"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["provider"] == "opencode-go", d
assert d["model"] == "new-model", d
assert d["api"] == "responses", d
assert d["url"] == sys.argv[2] + "/openai/v1/responses", d
PY
run_fyai config set model opencode-go/new-model
assert_status 0
run_fyai --set api=chat-completions api --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" "$MOCK_URL" <<'PY' || fail "new Go model chat route does not resolve"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["api"] == "chat-completions", d
assert d["url"] == sys.argv[2] + "/openai/v1/chat/completions", d
PY

# A session command runs the same refresh and commits to its branch.
set +e
"$FYAI_BIN" --color off --set display/markdown=false \
	-m opencode-go/deepseek-v4.1-flash -i \
	>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" <<'EOF'
/catalog refresh
/catalog get models/new-model-2026
/exit
EOF
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "catalog: refreshed opencode-go"
assert_stdout_contains "New Model"
assert_request 1 'r["method"] == "GET"'
assert_request 1 'r["path"] == "/v1/models"'
assert_request 1 'r["auth"] == ""'
assert_request 1 'r["x_opencode_session"] == ""'
mock_stop 2

# A list whose API base leaves the provider root is refused whole.
mock_start opencode_go_models_bad.json
run_fyai catalog set providers/opencode-go/models_url "$MOCK_URL/v1/models"
assert_status 0
run_fyai catalog refresh opencode-go --output json
assert_status_nonzero
assert_stderr_contains "outside the provider root"
run_fyai catalog get models/new-model-2026 --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "failed refresh changed the catalogue"
import json, sys
m = json.load(open(sys.argv[1]))
assert m["name"] == "new-model-2026", m
PY
mock_stop 1

# The embedded Go provider carries the public model list URL.
unset OPENCODE_GO_API_KEY
mkdir -p "$TEST_DIR/embedded" "$TEST_DIR/home-embedded"
export HOME="$TEST_DIR/home-embedded"
export XDG_CONFIG_HOME="$HOME/.config" XDG_STATE_HOME="$HOME/.local/state"
cd "$TEST_DIR/embedded"
"$FYAI_BIN" init >/dev/null 2>&1 || fail "fresh init failed"
run_fyai catalog get providers/opencode-go/models_url --output json
assert_status 0
assert_stdout_contains "https://opencode.ai/inference/go/v1/models"

pass
