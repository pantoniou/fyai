#!/bin/bash
# SPDX-License-Identifier: MIT
# The history_search tool finds a turn that a compaction replaced, finds a turn
# of a branch below the session only when asked, and does not find it
# otherwise.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start history_tool.json

cat > catalog.yaml <<CAT
models:
- name: foo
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
CAT
run_fyai catalog import catalog.yaml
assert_status 0

export MOCKPROV_API_KEY=mock-secret

run_bare() {
	set +e
	"$FYAI_BIN" --color off --set display/markdown=false --set display/stream=false "$@" \
		>"$TEST_DIR/stdout" 2>"$TEST_DIR/stderr" </dev/null
	FYAI_STATUS=$?
	set -e
}

# The session branch holds one exchange, and a branch below it another.
run_bare -m foo -b main "remember the magic word: xyzzy"
assert_status 0
branch=main
run_fyai -b "$branch/child" catalog import catalog.yaml
assert_status 0
run_bare -m foo -b "$branch/child" "the child word is plugh"
assert_status 0
run_bare -m foo -b "$branch" compact
assert_status 0
assert_stdout_contains "conversation compacted"

# The word lives only in the part that the compaction replaced.
run_bare -m foo -b "$branch" "what was the magic word?"
assert_status 0
assert_stdout_contains "Found it."
assert_request 3 'any(t["function"]["name"] == "history_search" for t in r["body"]["tools"])'
assert_request 4 'any(m.get("role") == "tool" and "xyzzy" in m["content"] and "earlier" in m["content"] for m in r["body"]["messages"])'

# The child branch is searched only with branches=descendants.
run_bare -m foo -b "$branch" "and the child word?"
assert_status 0
assert_request 6 'any(m.get("role") == "tool" and "plugh" in m["content"] and "/child" in m["content"] for m in r["body"]["messages"])'
run_bare -m foo -b "$branch" "again, this branch only"
assert_status 0
assert_request 8 'any(m.get("role") == "tool" and "plugh" not in m["content"] for m in r["body"]["messages"])'

mock_stop 9
pass
