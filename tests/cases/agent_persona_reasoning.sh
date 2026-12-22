#!/bin/bash
# SPDX-License-Identifier: MIT
# A persona that asks for reasoning effort starts on an endpoint that takes no
# reasoning options: the sub-agent runs without them.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start agent_persona_reasoning.json

run_fyai --set tools=true --set display/stream=false --set api=messages \
	 --set api_url="$MOCK_URL/v1/messages" -m mock-model \
	 --set 'agent/personas/explore/description=Read-only search.' \
	 --set 'agent/personas/explore/system_prompt=You are SCOUT.' \
	 --set 'agent/personas/explore/reasoning/effort=low' \
	 "delegate to the explore persona"
assert_status 0
assert_stdout_contains "Delegated and done."

assert_request 1 '"You are SCOUT" in json.dumps(r["body"])'
assert_request 1 '"reasoning" not in r["body"]'
assert_request 2 '"SUBAGENT_REPORT" in json.dumps(r["body"]["messages"])'

mock_stop 3
pass
