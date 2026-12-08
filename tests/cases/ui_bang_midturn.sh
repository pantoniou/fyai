#!/bin/bash
# SPDX-License-Identifier: MIT
# A bang line typed while a model turn is in flight starts its user shell
# beside the turn: the turnieres stalled answer still arrives on the first
# provider, and interrupting the turn afterwards stops the turn without
# taking the user shell down with it. The follow-up prompt then runs
# normally, proving the session survived both.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start bang_midturn.json

cat > catalog.yaml <<EOF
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
EOF
run_fyai catalog import catalog.yaml
assert_status 0

export MOCKPROV_API_KEY=mock-secret

# The bang shell announces itself while the first turn stalls; one Ctrl-T
# hands the keys back to the prompt, and Ctrl-C then interrupts the turn.
# /sessions must still list the user shell afterwards.
# The needle is the expanded home path: the typed echo holds only the
# literal $HOME, so it cannot trip the wait before the shell runs.
pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" --color off \
    --set display/work_zoom_rows=half \
    --set display/markdown=false --set display/stream=false \
    --set tools=false --set builtin_shell=false -i -m foo <<'PTY'
timeout: 40
rows: 60
steps:
  - type: first question
  - wait: first question
    timeout: 1.5
  - write: "!sh -c 'echo shell-home-is-$HOME; sleep 30'\n"
  - wait: first question
    timeout: 1.5
  - wait: shell-home-is-/
    timeout: session
  - wait-screen: "Ctrl-] returns to the prompt"
  - write: "\x14"
  - wait-gone: "Ctrl-] returns to the prompt"
  - write: "\x03"
  - wait-screen: interrupted
  - type: "/sessions"
  - wait-screen: bang-1
  - type: second question
  - wait-screen: The follow-up answer.
    timeout: session
PTY

# The shell ran beside the running turn (the steps wait for it before the
# interrupt), the interrupt landed on the turn, /sessions still lists the
# user shell afterwards, and the session answered the follow-up.
cast_grep "shell-home-is-/"
cast_grep interrupted
cast_grep bang-1
cast_grep "The follow-up answer."

# The interrupted turn reached the first provider; the follow-up
# after the interrupt ran there too.
mock_stop 2
assert_request 0 'r["path"] == "/v1/chat/completions"'
assert_request 0 'r["auth"] == "Bearer mock-secret"'
assert_request 1 'r["path"] == "/v1/chat/completions"'
assert_request 1 'any(m.get("role") == "user" and m.get("content") == "second question" for m in r["body"]["messages"])'

pass
