#!/bin/bash
# SPDX-License-Identifier: MIT
# A tool child is in a session of its own, which no signal of its parent
# reaches. When the parent is killed, the child ends the command of its call:
# a monitor and a shell call that hold a lock both give it up.
set -eu
. "$(dirname "$0")/../harness.sh"
command -v flock >/dev/null || exit 77

fyai_test_setup
mock_start tool_parent_killed.json
mkfifo monitor.ready shell.ready
exec 6<>monitor.ready 7<>shell.ready

"$FYAI_BIN" -b main -k test-key --color off --set api=chat-completions \
	--set display/stream=false --set tools=true \
	--set "api_url=$MOCK_URL/v1/chat/completions" -m mock-model \
	"Start the jobs" >out.txt 2>err.txt 6<&- 7<&- &
pid=$!

# Each command says its pid once it holds its lock.
read -r -t 30 monitor_pid <&6 || fail "the monitor did not start: $(cat err.txt)"
read -r -t 30 shell_pid <&7 || fail "the shell call did not start: $(cat err.txt)"
fyai_test_on_exit "kill $monitor_pid $shell_pid 2>/dev/null || true"
for name in monitor shell; do
	! flock -n "$name.lock" true || fail "the $name command holds no lock"
done

kill -9 "$pid"
wait "$pid" 2>/dev/null || true

for name in monitor shell; do
	flock -w 20 "$name.lock" true ||
		fail "the $name command outlived its killed parent"
done
mock_stop 1
pass
