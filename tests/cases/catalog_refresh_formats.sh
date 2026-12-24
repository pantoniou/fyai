#!/bin/bash
# SPDX-License-Identifier: MIT
# catalog refresh reads each list format, sends the API key only when the
# provider says that its list needs one, and keeps what a bare list of names
# does not describe.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start model_lists.json

cat > catalog.yaml <<EOF
models:
- name: kept-1
- name: known-2
- name: gone-3
providers:
- name: openai
  root_url: $MOCK_URL/oa
  models_url: $MOCK_URL/oa/v1/models
  models_format: openai
  models_key: true
  models:
  - canonical_id: kept-1
    provider_model_id: kept-1
    pricing:
      currency: USD
      unit: per_million_tokens
      input: 7
  - canonical_id: gone-3
    provider_model_id: gone-3
- name: anthropic
  root_url: $MOCK_URL/an
  models_url: $MOCK_URL/an/v1/models?limit=1000
  models_format: anthropic
  models_key: true
  models:
  - canonical_id: kept-1
    provider_model_id: kept-1
- name: openrouter
  root_url: $MOCK_URL/or
  models_url: $MOCK_URL/or/api/v1/models
  models_format: openrouter
  models:
  - canonical_id: gone-3
    provider_model_id: vendor/decider
- name: stray
  root_url: $MOCK_URL/elsewhere
  models_url: $MOCK_URL/oa/v1/models
  models_format: openai
  models_key: true
  models: []
EOF
run_fyai catalog import catalog.yaml
assert_status 0
unset ANTHROPIC_API_KEY OPENROUTER_API_KEY STRAY_API_KEY
export OPENAI_API_KEY=openai-list-key

# Bearer key; names only: the price stays, unknown names are not added.
run_fyai catalog refresh openai --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "wrong openai report"
import json, sys
d = json.load(open(sys.argv[1]))
assert d["models"] == 2 and d["added"] == 0, d
assert d["removed_ids"] == ["gone-3"], d
assert d["skipped_ids"] == ["text-embedding-x"], d
PY
assert_request 0 'r["auth"] == "Bearer openai-list-key"'
run_fyai catalog get providers/openai/models/kept-1 --output json
assert_status 0
assert_stdout_contains '"input": 7'

# A list that needs a key is not asked without one.
run_fyai catalog refresh anthropic
assert_status_nonzero
assert_stderr_contains "no API key"

export ANTHROPIC_API_KEY=anthropic-list-key
run_fyai catalog refresh anthropic --output json
assert_status 0
assert_request 1 'r["x_api_key"] == "anthropic-list-key"'
assert_request 1 'r["auth"] == ""'
assert_request 1 'r["anthropic_version"] == "2023-06-01"'
# The dated snapshot stands for the alias; a new one names its model.
run_fyai catalog get providers/anthropic --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "wrong anthropic offerings"
import json, sys
m = json.load(open(sys.argv[1]))["models"]
assert [(x["provider_model_id"], x["canonical_id"]) for x in m] == [
    ("kept-1", "kept-1"), ("fresh-9-20261101", "fresh-9")], m
PY

# A public list: no key, though one is at hand.
export OPENROUTER_API_KEY=openrouter-key
run_fyai catalog refresh openrouter --output json
assert_status 0
assert_request 2 'r["auth"] == ""'
run_fyai catalog get providers/openrouter --output json
assert_status 0
"$PYTHON" - "$TEST_DIR/stdout" <<'PY' || fail "wrong openrouter offerings"
import json, sys
m = json.load(open(sys.argv[1]))["models"]
assert [x["provider_model_id"] for x in m] == [
    "vendor/fresh-9:free", "vendor/decider"], m
assert m[0]["canonical_id"] == "fresh-9", m
assert m[0]["pricing"]["input"] == 0.035, m
assert m[0]["pricing"]["output"] == 0.1405, m
assert m[0]["reported_capabilities"] == ["tools", "reasoning", "temperature"], m
assert m[1]["canonical_id"] == "gone-3" and "pricing" not in m[1], m
PY

# The key never leaves the provider root.
export STRAY_API_KEY=stray-key
run_fyai catalog refresh stray
assert_status_nonzero
assert_stderr_contains "outside its root_url"
mock_stop 3

pass
