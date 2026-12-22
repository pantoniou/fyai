#!/bin/bash
# SPDX-License-Identifier: MIT
# An image in a tool result goes to a model that reads images as an image
# part, with its words; a model that reads text only gets the note of what it
# is. Audio is a note for both.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start mcp_stdio_twice.json
cd "$TEST_DIR"

cat > catalog.yaml <<CAT
models:
- name: img-chat
  modalities: [text, image]
  capabilities: []
- name: text-only
  modalities: [text]
  capabilities: []
providers:
- name: chat-prov
  root_url: $MOCK_URL
  endpoints:
  - protocol: chat_completions
    endpoint: /v1/chat/completions
  models:
  - canonical_id: img-chat
    provider_model_id: img-chat
  - canonical_id: text-only
    provider_model_id: text-only
CAT
run_fyai catalog import catalog.yaml
assert_status 0

run_model() {
	local model=$1
	run_fyai --new --set display/stream=false --set mcp/enabled=true \
		--set "mcp/servers/local={transport: stdio, command: '$PYTHON', args: ['$TESTS_DIR/mock/mock_mcp_stdio.py'], env: {MCP_STDIO_LOG: '$TEST_DIR/stdio-$model.jsonl', MCP_IMAGE: '1'}}" \
		-m "chat-prov/$model" "use local echo"
	assert_status 0
}

check() {
	"$PYTHON" - "$TEST_DIR/requests.jsonl" "$1" "$2" <<'PY' || fail "the image of the result for $1"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = json.dumps(reqs[int(sys.argv[3])]["body"]["messages"])
assert "[audio audio/wav, 3 bytes, not shown]" in text, text[-800:]
if sys.argv[2] == "img-chat":
    assert "data:image/png;base64,iVBORw0KGgo" in text, text[-800:]
    assert "image: image/png 1x1" in text, text[-800:]
else:
    assert "data:image" not in text, text[-800:]
    assert "[image image/png, 70 bytes, not shown]" in text, text[-800:]
PY
}

run_model img-chat
run_model text-only
check img-chat 1
check text-only 3
mock_stop 4
pass
