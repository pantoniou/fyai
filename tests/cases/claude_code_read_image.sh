#!/bin/bash
# SPDX-License-Identifier: MIT
# read_file on an image under the claude-code backend: the result that the CLI
# gets holds the words and the image as an MCP image block, so the model sees
# it and not only the name of it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
fake_claude_install claude_code_read_image.json

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >shot.png
cat > catalog.yaml <<CAT
models:
- name: img-cc
  modalities: [text, image]
  capabilities: []
providers: []
CAT
run_fyai catalog import catalog.yaml
assert_status 0

run_fyai --set "claude_code/command=$FAKE_CLAUDE" model claude-code/img-cc
assert_status 0
run_fyai --set sandbox_profile=none "look at shot.png"
assert_status 0
assert_stdout_contains "The CLI got the image."

"$PYTHON" - "$FAKE_CLAUDE_LOG" <<'PYEOF' || fail "the result of the CLI"
import json, sys
log = [json.loads(l) for l in open(sys.argv[1])]
calls = [e for e in log if e["event"] == "call"]
assert len(calls) == 1, calls
content = calls[0]["result"]["content"]
assert content[0]["type"] == "text" and content[0]["text"].startswith("image: shot.png"), content
img = [b for b in content if b["type"] == "image"]
assert len(img) == 1 and img[0]["mimeType"] == "image/png", content
assert img[0]["data"].startswith("iVBORw0KGgo"), content
PYEOF
pass
