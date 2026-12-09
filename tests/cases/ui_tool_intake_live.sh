#!/bin/bash
# SPDX-License-Identifier: MIT
# A running shell shows one title after its pending row closes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
"$PYTHON" - "$TEST_DIR/calls.json" <<'PY'
import json
import sys


def delta(**d):
    return {"choices": [{"index": 0, "delta": d}]}


def wait(name):
    return ': <"$TMPDIR/%s"' % name

# A silent start, as a download has, then output while the call is live.
prog = lambda lo, hi: ("for i in $(seq %d %d); do printf '%%dk of 12k\\n' $i; "
                       "done" % (lo, hi))
cmd = ("ls foo; " + wait("data") + "; " + prog(1, 40) + "; " + wait("more")
       + "; " + prog(41, 100) + "; echo; echo live-row; " + wait("go"))
head, tail = json.dumps({"command": cmd})[:40], json.dumps({"command": cmd})[40:]
call = lambda a: [{"index": 0, "id": "call_0", "type": "function",
                   "function": a}]
events = [delta(role="assistant"), delta(content="Running.\n\n"),
          delta(tool_calls=call({"name": "shell", "arguments": head})),
          delta(tool_calls=call({"arguments": tail})),
          {"choices": [{"index": 0, "delta": {},
                        "finish_reason": "tool_calls"}]}]
answer = [delta(role="assistant"), delta(content="All done."),
          {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}]
step = [{"sse": events, "done": True, "wait_after_event": [2],
         "wait_for": ["release-live"]}, {"sse": answer, "done": True}]
json.dump({"steps": step * 2}, open(sys.argv[1], "w"))
PY
mock_start "$TEST_DIR/calls.json"
mkfifo "$TMPDIR/data" "$TMPDIR/more" "$TMPDIR/go"
export TMPDIR
for mode in inline pane; do
pty_run "$TEST_DIR/$mode.out" \
    "$FYAI_BIN" -k test-key --theme dark -m mock-model \
    --set display/markdown=true --set display/stream=true \
    --set display/tool_display=$mode --set display/tool_update_interval_ms=0 \
    --set api=chat-completions \
    --set "api_url=$MOCK_URL/v1/chat/completions" -i <<PTY
rows: 30
cols: 100
steps:
  - type: run
  - wait-screen: "⋯"
  - touch: "$TEST_DIR/release-live"
  - wait-screen: "ls foo"
  - checkpoint: "$TEST_DIR/$mode.silent"
  - touch: "$TMPDIR/data"
  - wait-screen: "k of 12k"
  - checkpoint: "$TEST_DIR/$mode.part"
  - touch: "$TMPDIR/more"
  - wait-screen: live-row
  - checkpoint: "$TEST_DIR/$mode.live"
  - touch: "$TMPDIR/go"
  - wait-screen: All done.
PTY
rm -f "$TEST_DIR/release-live"
"$PYTHON" - "$TEST_DIR/$mode.silent" "$TEST_DIR/$mode.part" "$TEST_DIR/$mode.live" <<'PY' || fail "$mode: the pending row stays while the shell is live"
import sys
for f in sys.argv[1:]:
    rows = [l[2:] for l in open(f).read().split("\n")
            if l.startswith(("B|", "R|"))]
    heads = [r for r in rows if r.strip().lstrip("*•●").strip().startswith("shell")]
    assert len(heads) == 1 and "⋯" not in "".join(rows), f + "\n" + "\n".join(rows)
PY
done
mock_stop 4
pass
