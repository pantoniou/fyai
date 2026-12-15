#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify the fleet stream, `fleet watch --output json`: a snapshot first, then
# the events of a session that starts, waits on a question and gets an answer,
# numbered with no gap; `--count` and SIGTERM end the stream.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_supervise.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set 'api_key={type: env, value: MOCK_KEY}' >/dev/null 2>&1

# With no server the stream still starts, from the stored branches.
run_fyai fleet watch --output json --count 1
assert_status 0
assert_stdout_contains '"event": "snapshot"'
assert_stdout_contains '"seq": 1,'

"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'
mock_watch

SYNC="$HOME/sync"
mkdir -p "$SYNC"
mkfifo "$SYNC/stream" "$SYNC/started" "$SYNC/opened" "$SYNC/closed"

# Follow the stream: keep each event in a log, and tell the test when the
# events that it waits on come.
cat >"$TEST_DIR/follow.py" <<'PY'
import json, sys
log, sync = sys.argv[1], sys.argv[2]
seen = set()
def tell(what, text):
    if what in seen:
        return
    seen.add(what)
    with open('%s/%s' % (sync, what), 'w') as f:
        f.write(text + '\n')
with open(log, 'w') as out:
    for line in sys.stdin:
        out.write(line)
        out.flush()
        e = json.loads(line)
        if e['event'] == 'snapshot':
            tell('started', 'ok')
        elif e['event'] == 'question.opened' and e['name'] == '.:main':
            tell('opened', e['question']['id'])
        elif e['event'] == 'question.closed' and e['name'] == '.:main':
            tell('closed', e['id'])
PY
"$FYAI_BIN" fleet watch --output json >"$SYNC/stream" 2>"$TEST_DIR/watch.err" &
watcher=$!
"$PYTHON" "$TEST_DIR/follow.py" "$TEST_DIR/watch.jsonl" "$SYNC" <"$SYNC/stream" &
follower=$!
read -r _ <"$SYNC/started"

pty_run "$TEST_DIR/main.out" "$FYAI_BIN" -b main -i <<PTY &
timeout: 60
steps:
  - type: Ask me
  - wait-screen: "WHICH-COLOUR?"
    timeout: session
  - wait-screen: "You chose teal."
    timeout: session
PTY
driver=$!

# The question comes as an event, with the id that answers it.
read -r qid <"$SYNC/opened"
case "$qid" in
*:q*) ;;
*) fail "the question has no id: $qid" ;;
esac
run_fyai session answer --request "$qid" main teal-xyz
assert_status 0
read -r closed <"$SYNC/closed"
[ "$closed" = "$qid" ] || fail "another question closed: $closed, not $qid"
wait "$driver" || fail "the answer did not reach the question: $(tail -c 2000 "$TEST_DIR/main.out")"

kill -TERM "$watcher"
wait "$watcher" || true
wait "$follower" || fail "the follower failed: $(cat "$TEST_DIR/watch.jsonl")"

"$PYTHON" - "$TEST_DIR/watch.jsonl" <<'PY' || fail "bad stream: $(cat "$TEST_DIR/watch.jsonl") $(cat "$TEST_DIR/watch.err")"
import json, sys
events = [json.loads(l) for l in open(sys.argv[1])]
assert events[0]['event'] == 'snapshot', events[0]
assert [e['seq'] for e in events] == list(range(1, len(events) + 1)), events
kinds = [(e['event'], e.get('name')) for e in events]
opened = kinds.index(('question.opened', '.:main'))
closed = kinds.index(('question.closed', '.:main'))
assert opened < closed, kinds
states = [(e['from'], e['state']) for e in events
          if e['event'] == 'state' and e['name'] == '.:main']
assert ('running', 'waiting') in states, states
assert ('waiting', 'running') in states, states
for e in events:
    assert isinstance(e['time'], int), e
    if e['event'] == 'question.opened':
        q = e['question']
        assert 'WHICH-COLOUR?' in q['text'] and q['count'] == 1, q
PY
pass
