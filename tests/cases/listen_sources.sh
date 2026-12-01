#!/bin/bash
# SPDX-License-Identifier: MIT
# A session that no server runs takes event sources at the socket of
# --listen-sources: the generator attaches the source that `sources` lists,
# its events are checked, routed and acknowledged as at the root session of a
# server, and one that wakes the model reaches it as external data. A name that
# is not listed is refused. The socket has mode 0600 and goes with the session;
# a stale one is replaced, and one that answers is refused.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_lines_conversation.json
SOCK="$TEST_DIR/sources.sock"
LOG="$TEST_DIR/listen.log"
cat >"$TEST_DIR/sources.yaml" <<YAML
sources:
  gen:
    trust: anyone
    route: [{when: {properties: {data: {properties: {text: {const: "drop me"}}}}}, do: drop}]
YAML

# The generator starts first: the library tries again until the socket is there.
"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_listen.py" "$SOCK" "$LOG" \
	"$FYAI_TIMEOUT_SCALE" >"$TEST_DIR/gen.out" 2>&1 &
GEN=$!
fyai_test_on_exit 'kill "$GEN" 2>/dev/null || true'

pty_run "$TEST_DIR/pty.out" \
    "$FYAI_BIN" -k test-key --set display/stream=false \
    --set api=chat-completions --config "$TEST_DIR/sources.yaml" \
    --listen-sources "$SOCK" \
    --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model -i <<'PTY'
timeout: 30
steps:
  - wait: Noted.
    timeout: session
  - type: /mcp
  - wait: tunnel
  - type: /exit
PTY
wait "$GEN" || fail "the generator did not finish: $(cat "$TEST_DIR/gen.out") $(cat "$LOG" 2>/dev/null)"

"$PYTHON" -I - "$LOG" <<'PY' || fail "the generator did not see what was expected: $(cat "$LOG")"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1])]
def first(key):
    return next(r[key] for r in rows if key in r)
acks = {r["ack"]["id"]: r["ack"] for r in rows if "ack" in r}
assert first("attached")["name"] == "gen", rows
# The event that wakes the model and the one that the route drops are
# acknowledged, the second as dropped; the kind refuses the third.
assert acks["n1"].get("cursor") == "c1" and not acks["n1"].get("dropped"), acks
assert acks["n2"].get("dropped"), acks
rej = first("rejected")
assert rej["id"] == "n3" and rej["problems"], rej
# A name that `sources` does not list is refused, and says how to list it.
assert first("other") == "refused", rows
assert "not listed in `sources`" in next(r["why"] for r in rows if "why" in r), rows
assert any(r.get("done") for r in rows), rows
PY

# The model got the event as external data of the source, with the trust of its
# entry, and never the one that the route dropped.
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" <<'PY' || fail "the model did not get the event as expected"
import json, sys
reqs = [json.loads(l) for l in open(sys.argv[1])]
text = "\n".join(m["content"] for r in reqs for m in r["body"]["messages"]
                 if m.get("role") == "user" and isinstance(m.get("content"), str))
assert '<external-data source="gen" kind="note" id="n1"' in text, text
assert "hello from a generator" in text, text
assert "trust: anyone" in text, text
assert "drop me" not in text, text
PY
[ ! -e "$SOCK" ] || fail "the socket stays after the session"
# /mcp shows the attached source, as attached or detached by then.
"$PYTHON" -I - "$TEST_DIR/pty.out" <<'PY' || fail "/mcp does not show the attached source"
import re, sys
raw = open(sys.argv[1], encoding="utf-8", errors="replace").read()
text = re.sub(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)", "", raw)
assert re.search(r"\| gen \| (ready|detached) \| tunnel \|", text), text
PY

# A stale socket, which a session that died left, is replaced, and the socket is
# private and goes with the session; a socket that answers is not taken.
"$PYTHON" -I - "$TEST_DIR/stale.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX)
s.bind(sys.argv[1])
s.close()
PY
"$FYAI_BIN" -k test-key --set display/stream=false --set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model \
	--listen-sources "$TEST_DIR/stale.sock" hello >"$TEST_DIR/stale.out" 2>&1 ||
	fail "a stale socket is not replaced: $(cat "$TEST_DIR/stale.out")"
[ ! -e "$TEST_DIR/stale.sock" ] || fail "the socket stays after a batch session"

"$PYTHON" -I - "$TEST_DIR/live.sock" "$TEST_DIR/live.ready" <<'PY' &
import os, socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.bind(sys.argv[1])
s.listen(1)
open(sys.argv[2], "w").close()
time.sleep(60)
PY
LIVE=$!
fyai_test_on_exit 'kill "$LIVE" 2>/dev/null || true'
for _ in $(seq 1 50); do [ -e "$TEST_DIR/live.ready" ] && break; sleep 0.1; done
if "$FYAI_BIN" -k test-key --set display/stream=false --set api=chat-completions \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model \
	--listen-sources "$TEST_DIR/live.sock" hello >"$TEST_DIR/live.out" 2>&1; then
	fail "a socket that answers is taken"
fi
grep -q "cannot bind" "$TEST_DIR/live.out" || fail "no reason: $(cat "$TEST_DIR/live.out")"
[ -S "$TEST_DIR/live.sock" ] || fail "the socket of the other process was removed"
