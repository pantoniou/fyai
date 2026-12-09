#!/bin/bash
# SPDX-License-Identifier: MIT
# read_file on an image gives the image to a model that reads images, in the
# shape each grammar carries a tool result: Responses and Messages hold it in
# the result, and Chat Completions, whose tool message is text, follows the
# result with a user message that holds it. A model with no image modality is
# told the name and the size.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start tool_read_image.json

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >shot.png

cat > catalog.yaml <<EOF
models:
- name: img-resp
  modalities: [text, image]
  capabilities: []
- name: img-chat
  modalities: [text, image]
  capabilities: []
- name: img-msg
  modalities: [text, image]
  capabilities: []
- name: text-only
  modalities: [text]
  capabilities: []
providers:
- name: resp-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: responses
    endpoint: /v1/responses
  models:
  - canonical_id: img-resp
    provider_model_id: img-resp
- name: chat-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /v1/chat/completions
  models:
  - canonical_id: img-chat
    provider_model_id: img-chat
- name: msg-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: messages
    endpoint: /v1/messages
  models:
  - canonical_id: img-msg
    provider_model_id: img-msg
- name: text-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: responses
    endpoint: /v1/responses
  models:
  - canonical_id: text-only
    provider_model_id: text-only
EOF
run_fyai catalog import catalog.yaml
assert_status 0

run_fyai --new --set display/stream=false --set sandbox_profile=none \
	 -m resp-prov/img-resp "look at shot.png"
assert_status 0
assert_stdout_contains "Looked under Responses."
assert_request 1 'any(i.get("type") == "function_call_output" and isinstance(i["output"], list) and any(p.get("type") == "input_image" and p["image_url"].startswith("data:image/png;base64,iVBORw0KGgo") for p in i["output"]) and any(p.get("type") == "input_text" and p["text"].startswith("image: shot.png") for p in i["output"]) for i in r["body"]["input"])'

run_fyai --new --set display/stream=false --set sandbox_profile=none \
	 -m chat-prov/img-chat "look at shot.png"
assert_status 0
assert_stdout_contains "Looked under Chat."
assert_request 3 'any(m.get("role") == "tool" and isinstance(m["content"], str) and m["content"].startswith("image: shot.png") for m in r["body"]["messages"])'
assert_request 3 '[m["role"] for m in r["body"]["messages"]][-2:] == ["tool", "user"]'
assert_request 3 'any(p.get("type") == "image_url" for p in r["body"]["messages"][-1]["content"])'

run_fyai --new --set display/stream=false --set sandbox_profile=none \
	 -m msg-prov/img-msg "look at shot.png"
assert_status 0
assert_stdout_contains "Looked under Messages."
assert_stdout_not_contains "iVBORw0KGgo"

# The stored result exports as its words and the name of the image, and the
# export reads back.
run_fyai export -o "$TEST_DIR/out.md"
assert_status 0
grep -q "image: shot.png" "$TEST_DIR/out.md" || fail "the export lost the result"
! grep -q "iVBORw0KGgo" "$TEST_DIR/out.md" || fail "the export holds the bytes"
assert_request 5 'any(b.get("type") == "tool_result" and isinstance(b["content"], list) and any(x.get("type") == "image" and x["source"]["media_type"] == "image/png" for x in b["content"]) for m in r["body"]["messages"] if isinstance(m["content"], list) for b in m["content"])'

mock_stop 6
pass
