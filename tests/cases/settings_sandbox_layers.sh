#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that the model can propose sandbox layers and cannot apply them: with
# `model_access: write` the change still waits for the user, the diff shows the
# composed policy, and `config approve` applies it. A layer that keeps a
# provider credential is refused, as is a change of the profile.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start settings_sandbox_layers.json
for kv in api=chat-completions display/stream=false tools=true model_access=write \
	  "api_url=$MOCK_URL/v1/chat/completions" model=mock-model sandbox_profile=dev; do
	"$FYAI_BIN" config set "${kv%%=*}" "${kv#*=}" >/dev/null 2>&1 || fail "cannot set ${kv%%=*}"
done

run_fyai -k test-key "propose"
assert_status 0

assert_request 1 '"pending" in r["body"]["messages"][-1]["content"]'
assert_request 2 '"is a provider credential" in r["body"]["messages"][-1]["content"]'
assert_request 3 '"sandbox_profile is read" in r["body"]["messages"][-1]["content"]'
# What the layer does, for the session that would have it, ahead of the keys.
assert_request 1 '"sandbox-if-layer-devserver-is-added" not in r["body"]["messages"][-1]["content"]'
assert_request 1 '"sandbox-of-this-session" in r["body"]["messages"][-1]["content"]'
assert_request 1 '"8123" in r["body"]["messages"][-1]["content"]'
assert_request 4 '"sandbox-if-layer-unused-is-added" in r["body"]["messages"][-1]["content"]'
assert_request 5 '"does not exist" in r["body"]["messages"][-1]["content"]'
assert_request 5 '"`reveal`" in r["body"]["messages"][-1]["content"]'

run_fyai config get sandbox_layer
assert_stdout_not_contains devserver
run_fyai config review p1
assert_status 0
assert_stdout_contains sandbox-of-this-session
assert_stdout_contains 8123
run_fyai config get sandbox_layer
assert_stdout_not_contains devserver

run_fyai config approve p1
assert_status 0
run_fyai config get sandbox_layer
assert_stdout_contains devserver
run_fyai sandbox policy
assert_stdout_contains 8123

mock_stop 6
pass
