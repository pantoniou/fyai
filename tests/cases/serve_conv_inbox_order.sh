#!/bin/bash
# SPDX-License-Identifier: MIT
# A lane keeps its order. A delivery that an earlier owner committed to the
# inbox of the conversation, and that no member took, is read before the event
# that starts the member next: the member that the new event starts has the
# message of the event first, and takes what the inbox holds before it.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_conv_inbox_order.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create template >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create rooms/r1 >/dev/null 2>&1) ||
	fail "cannot make the project, its template and the room"

cat >"$TEST_DIR/serve.yaml" <<YAML
sources:
  slack:
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
# Two deliveries of the lane of the source that no member took.
"$FYAI_BIN" inbox add rooms/r1 conv.slack "[message 'slack']
earlier one" >/dev/null 2>&1 || fail "cannot add the first delivery"
"$FYAI_BIN" inbox add rooms/r1 conv.slack "[message 'slack']
earlier two" >/dev/null 2>&1 || fail "cannot add the second delivery"
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

mock_watch
"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_conv.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
	"$TEST_DIR/gen.log" "$FYAI_TIMEOUT_SCALE" send e1 r1 "later three" ack e1 \
	>"$TEST_DIR/gen.out" 2>&1 ||
	fail "the generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$TEST_DIR/gen.log")"
wait_requests 3

"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the lane did not keep its order"
import json, sys
reqs = [json.loads(l)["body"] for l in open(sys.argv[1])]
text = "\n".join(m["content"] for m in reqs[-1]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
for want in ("earlier one", "earlier two", "later three"):
    assert text.count(want) == 1, (want, text)
assert text.index("earlier one") < text.index("earlier two") < \
    text.index("later three"), text
PY
"$FYAI_BIN" inbox list --output json rooms/r1 >"$TEST_DIR/inbox.json" 2>&1
[ "$(grep -c '"lane"' "$TEST_DIR/inbox.json")" -eq 0 ] ||
	fail "the inbox is not empty: $(cat "$TEST_DIR/inbox.json")"
pass
