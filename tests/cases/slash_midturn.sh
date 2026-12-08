#!/bin/bash
# SPDX-License-Identifier: MIT
# Slash commands typed while a model turn is in flight: a read-only slash
# (/status) runs beside the turn, while a mutating slash (/model baz) stays
# queued and runs only once the turn is done. The turn itself is unaffected
# in both cases: its stalled answer still arrives on the first provider.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start slash_midturn.json

# Two providers, both speaking chat_completions at the mock, told apart by
# endpoint path, wire id and api-key env var.
cat > catalog.yaml <<EOF
models:
- name: foo
  capabilities: []
- name: baz
  capabilities: []
providers:
- name: mockprov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /v1/chat/completions
  models:
  - canonical_id: foo
    provider_model_id: bar
- name: otherprov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /v2/chat/completions
  models:
  - canonical_id: baz
    provider_model_id: qux
EOF
run_fyai catalog import catalog.yaml
assert_status 0

export MOCKPROV_API_KEY=mock-secret
export OTHERPROV_API_KEY=other-secret

# Leg 1: /status typed while the first turn stalls runs beside it. The
# script only paces the run; the recording says what the screen showed and
# when. Command output goes to the transcript, where the whole table shows.
pty_run "$TEST_DIR/immediate.out" \
    "$FYAI_BIN" --color off \
    --set display/markdown=false --set display/stream=false \
    --set display/command_output=transcript \
    --set tools=false --set builtin_shell=false -i -m foo <<'PTY'
steps:
  - type: first question
  - wait-file: "${TEST_DIR}/served"
    equals: "1"
    timeout: 1.5
  - write: "/status\n"
  - wait-screen: Usage / calls
    timeout: session
  - touch: "${TEST_DIR}/release-1"
  - wait-screen: The stalled answer.
    timeout: session
  - type: second question
  - wait-screen: The follow-up answer.
PTY

# Step 5 releases the stalled answer. The report was on the screen before
# it, with no call counted yet, and the answer was not: the report ran
# beside the turn and did not wait behind it.
cast_grep "Usage / calls" --to "step 5"
cast_grep "| Usage / calls | 0 |" --to "step 5"
cast_grep_not "The stalled answer." --to "step 5"
cast_grep "The stalled answer."

# Both turns ran on the first provider: the mid-turn read disturbed
# neither the running turn nor the session model. The mock stays up for
# the second leg, which consumes the remaining scenario steps.
assert_request 0 'r["path"] == "/v1/chat/completions"'
assert_request 0 'r["auth"] == "Bearer mock-secret"'
assert_request 1 'r["path"] == "/v1/chat/completions"'
assert_request 1 'r["auth"] == "Bearer mock-secret"'

# Leg 2: /model typed while the first turn stalls stays queued: the
# switch does not run while the turn waits, the stalled answer arrives on
# the first provider, and the follow-up prompt afterwards uses the switch.
pty_run "$TEST_DIR/queued.out" \
    "$FYAI_BIN" --color off \
    --set display/markdown=false --set display/stream=false \
    --set display/command_output=transcript \
    --set tools=false --set builtin_shell=false -i -m foo <<'PTY'
steps:
  - type: first question
  - wait-file: "${TEST_DIR}/served"
    equals: "3"
    timeout: 1.5
  - write: "/model baz\n"
  - wait-screen: "/model baz"
    timeout: 1.5
  - touch: "${TEST_DIR}/release-2"
  - wait-screen: The stalled answer.
    timeout: session
  - type: second question
  - wait-screen: The follow-up answer.
PTY

cast_grep_not "model: qux (provider otherprov" --to "step 5"
cast_grep "model: qux (provider otherprov"

# The first turn ran on the first provider; the follow-up after the
# queued switch ran on the second.
mock_stop 4
assert_request 2 'r["path"] == "/v1/chat/completions"'
assert_request 2 'r["auth"] == "Bearer mock-secret"'
assert_request 3 'r["path"] == "/v2/chat/completions"'
assert_request 3 'r["auth"] == "Bearer other-secret"'
assert_request 3 'any(m.get("role") == "user" and m.get("content") == "second question" for m in r["body"]["messages"])'

pass
