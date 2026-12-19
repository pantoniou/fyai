#!/bin/bash
# SPDX-License-Identifier: MIT
# A persona model pinned to a provider that offers it is sent under the wire id
# of that offering, not with the provider prefix.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_persona.json

cat > catalog.yaml <<YAML
models:
- name: mock-model
  capabilities: []
- name: mock-model-mini
  capabilities: []
providers:
- name: mockprov
  root_url: $MOCK_URL
  endpoints:
  - protocol: responses
    endpoint: /v1/responses
  models:
  - canonical_id: mock-model
    provider_model_id: mock-model
  - canonical_id: mock-model-mini
    provider_model_id: mock-model-mini
YAML
run_fyai catalog import catalog.yaml
assert_status 0

export MOCKPROV_API_KEY=test-env-key
set +e
"$FYAI_BIN" --color off \
	 --set tools=true --set display/stream=false -m mockprov/mock-model \
	 --set 'agent/personas/explore/description=Read-only search.' \
	 --set 'agent/personas/explore/model=mockprov/mock-model-mini' \
	 "delegate to the explore persona" \
	 >"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
FYAI_STATUS=$?
set -e
assert_status 0
assert_stdout_contains "Delegated and done."

assert_request 1 'r["body"]["model"] == "mock-model-mini"'
assert_request 2 'r["body"]["model"] == "mock-model"'

mock_stop 3
pass
