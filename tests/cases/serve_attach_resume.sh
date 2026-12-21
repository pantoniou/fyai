#!/bin/bash
# SPDX-License-Identifier: MIT
# The lifetime of an event source that attaches (doc/event-attach-sdd.md,
# section 7). A generator that goes keeps the state of its name for the
# grace: the same name that attaches again learns the cursor, in the answer of
# the attach and in the stream, an acknowledgement that came after it went
# counts, and a resend of an event that fyai has is dropped. After the grace
# only the cursor stays, in the project, and the ids are gone. A generator
# that sends no heartbeats is given up and its connection closes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start serve_lines_conversation.json
export MOCK_KEY=test-key
set_common=(--set api=chat-completions --set display/stream=false
	    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model
	    --set 'api_key={type: env, value: MOCK_KEY}')
"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1
mkdir -p a/.git
(cd a && "$FYAI_BIN" init >/dev/null 2>&1 &&
	"$FYAI_BIN" "${set_common[@]}" >/dev/null 2>&1 &&
	"$FYAI_BIN" branch create template >/dev/null 2>&1) ||
	fail "cannot make the project and its template"

cat >"$TEST_DIR/serve.yaml" <<YAML
sources:
  slack:
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
  short:
    grace: 1
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
  mute:
    heartbeat: 1
    route: [{do: {wake: branch-per-conversation, from: template, branch: rooms}}]
YAML
cd a
"$FYAI_BIN" --config "$TEST_DIR/serve.yaml" -b owner serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'

# The modes use sources of their own (slack, short, mute) and the grace and
# the pings are real waits, so they run side by side.
run_mode() {
	"$PYTHON" -I "$TESTS_DIR/mock/mock_attach_source.py" "$TEST_DIR/a/.fyai/unix/remote.sock" \
		"$TEST_DIR/$1.log" "$FYAI_TIMEOUT_SCALE" "$1" >"$TEST_DIR/$1.out" 2>&1
}
run_mode resume & pid_resume=$!
run_mode grace & pid_grace=$!
run_mode mute & pid_mute=$!
for m in resume grace mute; do
	eval "pid=\$pid_$m"
	wait "$pid" ||
		fail "the generator ($m) did not finish: $(cat "$TEST_DIR/$m.out") $(cat "$TEST_DIR/$m.log" 2>/dev/null)"
done

# The cursors that the branch of the owner holds, from the published root.
"$FYAI_BIN" inbox list --cursors --output json owner >"$TEST_DIR/cursors.json" 2>&1 ||
	fail "cannot list the cursors: $(cat "$TEST_DIR/cursors.json")"

"$PYTHON" -I - "$TEST_DIR" <<'PY' || fail "the lifetime of the sources is not as expected"
import json, sys
d = sys.argv[1]

def rows(mode):
    return [json.loads(l) for l in open(f"{d}/{mode}.log")]

def got(mode):
    return [r["got"] for r in rows(mode) if "got" in r]

def acks(mode, ident):
    return [m["params"] for m in got(mode)
            if m.get("method") == "notifications/io.github.pantoniou.fyai/outcome"
            and m["params"].get("eventId") == ident
            and m["params"]["outcome"] in ("published", "dropped")]

# resume: the first attach has no cursor; the one after the end of the
# generator learns c5, which was acknowledged after it went; the stream says
# so too; e1 and e5 sent again are dropped (one ack each over both
# connections, none of the resends), and e6 is taken.
r = rows("resume")
inits = [x["stream"] for x in r if "stream" in x]
assert not inits[0].get("cursor"), inits
assert inits[-1].get("cursor") == "c5", inits
assert len(acks("resume", "e1")) == 1, acks("resume", "e1")
assert len(acks("resume", "e5")) <= 1, acks("resume", "e5")
assert acks("resume", "e6") and acks("resume", "e6")[0]["cursor"] == "c6"
rejected = [m for m in got("resume") if m.get("method") ==
            "notifications/io.github.pantoniou.fyai/outcome" and
            m["params"]["outcome"] == "rejected"]
assert not rejected, rejected

# grace: after it the cursor is k1 (from the project), and the ids are gone:
# the resend of s1 is taken again, so s1 is acknowledged twice over both.
r = rows("grace")
assert [x for x in r if "after_grace" in x][0]["after_grace"]["cursor"] == "k1", r
assert len(acks("grace", "s1")) == 2, acks("grace", "s1")
# The cursor is in the store, in the root of the owner's branch: no file.
import os
assert not os.path.exists(f"{d}/a/.fyai/sources"), os.listdir(f"{d}/a/.fyai")
held = {r["source"]: r["cursor"] for r in json.load(open(f"{d}/cursors.json"))}
assert held.get("short") == "k1", held
assert held.get("slack") == "c6", held

# mute: given up after three silent heartbeats, long before the timeout of a request.
r = rows("mute")
gave = [x["gave_up"] for x in r if "gave_up" in x][0]
assert 2 <= gave < 25, gave
assert any(x.get("done") for x in r), r
PY

# The room of the resumed source got each message once: the last turn of its
# conversation holds one message for each of the events, not two.
"$PYTHON" -I - "$TEST_DIR/requests.jsonl" "$((60 * FYAI_TIMEOUT_SCALE))" <<'PY' || fail "a message reached its room twice, or not at all"
import json, sys, time
path, deadline = sys.argv[1], time.monotonic() + float(sys.argv[2])
def users(r):
    return [m["content"] for m in r["messages"]
            if m.get("role") == "user" and isinstance(m.get("content"), str)]
while time.monotonic() < deadline:
    try:
        reqs = [json.loads(l)["body"] for l in open(path)]
    except FileNotFoundError:
        reqs = []
    last = [r for r in reqs if any("hello six" in u for u in users(r))]
    if last:
        us = users(last[-1])
        for want in ("hello one", "hello five", "hello six"):
            n = sum(want in u for u in us)
            assert n == 1, (want, n, us)
        sys.exit(0)
    time.sleep(0.05)
sys.exit(1)
PY
pass
