#!/bin/bash
# SPDX-License-Identifier: MIT
# What a monitor prints and how it ends are events of the built-in source
# `monitor`. With no setting the model reads them as it always has. A route of
# `monitor.events` that drops the events of a monitor by its name (its
# principal) discards its lines, and the other monitor is not touched; `trust` marks the events as data of a sender that is not the owner.
set -eu
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup

# One run, on a branch of its own so that the history of an earlier run is not
# in its requests: the monitor `feed` prints its line after a second; `noise` prints
# at once and ends. The model waits for `noise`, then for `feed`: the first
# wait returns the lines of `noise` unless a route drops them (it then
# returns when its time is up). The end of a monitor waits for the turn to end,
# so `event_command` tries the kind `ended`.
run_with() {
	local branch="$1"

	shift
	mock_start monitor_source_route.json
	run_fyai -b "$branch" --set api=chat-completions --set display/stream=false \
		 --set tools=true "$@" \
		 --set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model \
		 "watch them"
	assert_status 0
	assert_stdout_contains 'finished.'
}
texts() {
	"$PYTHON" - "$TEST_DIR/requests.jsonl" <<'PY'
import json, sys
last = json.loads(open(sys.argv[1]).read().splitlines()[-1])["body"]
print("\n".join(m["content"] for m in last["messages"]
                if m.get("role") in ("tool", "user") and isinstance(m.get("content"), str)))
PY
}

# No setting: the text is the one that the model has always got.
run_with plain
out=$(texts)
for want in "[monitor 'feed'] line-feed" "[monitor 'noise'] line-noise"; do
	case "$out" in *"$want"*) ;; *) fail "missing '$want' with no route: $out" ;; esac
done
case "$out" in *"not the owner"*) fail "the events of a monitor are marked as data: $out" ;; esac
mock_stop 4

# A route that drops the monitor `noise`: its lines are gone, and `feed`
# reaches the model as before.
rm -f "$TEST_DIR/requests.jsonl"
run_with dropped --set 'monitor/events/route=[{when: {properties: {principal: {const: noise}}}, do: drop}]'
out=$(texts)
case "$out" in *"[monitor 'feed'] line-feed"*) ;; *) fail "feed was dropped: $out" ;; esac
case "$out" in *"line-noise"*) fail "the lines of noise were not dropped: $out" ;; esac
mock_stop 4

# A monitor that principals does not make an owner is data: the text is the
# same, with the note that the sender is not the owner.
rm -f "$TEST_DIR/requests.jsonl"
run_with trusted --set 'monitor/events/trust=anyone'
out=$(texts)
case "$out" in *"[monitor 'noise'] line-noise"*) ;; *) fail "the lines changed: $out" ;; esac
case "$out" in *"The sender is not the owner (trust: anyone)"*) ;;
	*) fail "no note of the trust: $out" ;; esac
mock_stop 4
pass
