#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify `fleet top` with the Rex host: a session that waits on a question is
# listed first with its question, the policy opens a question pane for it in
# a block of Rex beside the overview, an answer typed in the overview reaches
# the question by its id, and the pane closes when the session stops
# needing it. A fake `rex` on PATH records each command and names blocks.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
mock_start fleet_supervise.json
export MOCK_KEY=test-key
"$FYAI_BIN" --set api=chat-completions --set display/stream=false \
    --set "api_url=$MOCK_URL/v1/chat/completions" --set model=mock-model \
    --set 'api_key={type: env, value: MOCK_KEY}' \
    --set fleet/top/hold_ms=0 >/dev/null 2>&1

"$FYAI_BIN" serve --daemon >"$TEST_DIR/serve.out" 2>&1 ||
	fail "the server did not start: $(cat "$TEST_DIR/serve.out")"
fyai_test_on_exit '"$FYAI_BIN" serve stop >/dev/null 2>&1 || true'
mock_watch

# A fake rex: `run` names a block and keeps it open, `block ls` lists the
# open ones and the block that holds the overview (REX_BLOCK), `block close`
# closes one. Nothing runs in a block.
mkdir -p "$TEST_DIR/bin"
REX_LOG="$TEST_DIR/rex.log"
REX_OPEN="$TEST_DIR/rex.open"
: >"$REX_LOG"
: >"$REX_OPEN"
cat >"$TEST_DIR/bin/rex" <<EOF
#!/bin/bash
echo "\$*" >>"$REX_LOG"
case "\$1" in
version) echo "rex 1.0.1" ;;
--version) echo "Error: unknown flag: --version" >&2; exit 2 ;;
esac
case "\$1 \$2" in
"run "*)
	n=\$(wc -l <"$REX_LOG")
	echo "blk-\$n" >>"$REX_OPEN"
	printf '{"anchor_id": "blk-0", "block_ids": ["blk-%s"], "split_ids": ["split-%s"]}\n' "\$n" "\$n" ;;
"block ls")
	printf '{"blocks": [{"block_id": "top-block", "label": "top"}'
	sep=,
	while read -r b; do printf '%s{"block_id": "%s", "label": "x"}' "\$sep" "\$b"; sep=,; done <"$REX_OPEN"
	printf ']}\n' ;;
"block close")
	grep -vx -- "\$3" "$REX_OPEN" >"$REX_OPEN.new" || true
	mv "$REX_OPEN.new" "$REX_OPEN" ;;
esac
exit 0
EOF
chmod +x "$TEST_DIR/bin/rex"

# The session main waits on a question.
SYNC="$HOME/sync"
mkdir -p "$SYNC"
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

# The overview, in a block of Rex.
PATH="$TEST_DIR/bin:$PATH" REX_BLOCK=top-block \
	pty_run "$TEST_DIR/top.out" "$FYAI_BIN" fleet top <<PTY ||
rows: 30
cols: 140
ready: "fyai fleet top"
timeout: 60
steps:
  - wait-screen: "WHICH-COLOUR?"
    timeout: session
  - wait-screen: "host rex"
  - wait-file: "$REX_LOG"
    contains: "--view question -- .:main"
    timeout: session
  - wait-screen: "question"
  - write: "a"
  - wait-screen: "answer .:main:"
  - type: teal-xyz
  - wait-screen: "answered .:main"
    timeout: session
  - wait-file: "$REX_LOG"
    contains: "block close blk-"
    timeout: session
  - write: "q"
exit:
  send: false
PTY
	fail "the overview failed: $(tail -c 3000 "$TEST_DIR/top.out")"
wait "$driver" || fail "the answer did not reach the question: $(tail -c 2000 "$TEST_DIR/main.out")"

# The block opened beside the overview, with the session as its label and
# the pane command as its program.
grep -qF -- "run --split=right --focus=false --cwd $TEST_DIR --label fyai .:main --json -b top-block -- " "$REX_LOG" ||
	fail "rex did not open the question pane beside the overview: $(cat "$REX_LOG")"
grep -qF -- "fleet pane --view question -- .:main" "$REX_LOG" ||
	fail "the pane does not run the question view: $(cat "$REX_LOG")"
# No block stays open: the policy closed its panes, and the overview closed
# the remaining panes when it ended.
[ ! -s "$REX_OPEN" ] || fail "blocks stayed open: $(cat "$REX_OPEN") $(cat "$REX_LOG")"
pass
