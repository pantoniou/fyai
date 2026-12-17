#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that view enter --lockdown and --profile confine the command as a tool call of a
# session under /session sandbox profile lockdown: the lockdown profile denies ~/.ssh and
# supported network operations, and the command can still change the root of
# the project.
# Without the option, the view alone confines the command.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
. "$(dirname "$0")/../harness.sh"
FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
unset FYAI_TEST_NO_HOST_WARNINGS
unshare -Urnm true 2>/dev/null || exit 77
# The scratch directory of a view lies outside the project and does not cover HOME.
mkdir -p tmp project/src "$HOME/.ssh"
export TMPDIR="$TEST_DIR/tmp"

printf 'secret\n' > "$HOME/.ssh/id"
printf 'main\n' > project/src/main.c
# A listener on localhost, for the egress check.
mock_start agent_sandbox.json

run_fyai view create demo project
assert_status 0

# The environment of the command is sanitized: the port goes in the text.
probe='cat "$HOME/.ssh/id" >/dev/null 2>&1 && echo ssh-readable || echo ssh-denied
if [ "$(stat -f -c %T /run)" = tmpfs ] && [ -z "$(find /run/ -mindepth 1 ! -type d ! -path "$(realpath /etc/resolv.conf 2>/dev/null)")" ]; then echo run-empty; touch /run/fyai-view-marker && echo run-writable; fi
if [ "$(stat -f -c %T /tmp)" = tmpfs ] && file=$(mktemp /tmp/fyai-view-XXXXXX); then rm "$file"; echo scratch-writable; fi
bash -c "exec 3<>/dev/tcp/127.0.0.1/'"$MOCK_PORT"'" 2>/dev/null && echo net-open || echo net-denied
bash -c "exec 3<>/dev/udp/127.0.0.1/'"$MOCK_PORT"'" 2>/dev/null && echo udp-open || echo udp-denied
touch new && mv new renamed && rm renamed && mkdir d && rmdir d && echo root-writable
touch src/new && rm src/main.c src/new && echo below-writable; true'

run_fyai view enter demo sh -c "$probe"
assert_status 0
assert_stdout_contains 'ssh-readable'
assert_stdout_contains 'net-open'
assert_stdout_contains 'udp-open'
assert_stdout_contains 'root-writable'
assert_stdout_contains 'below-writable'

run_fyai view enter --lockdown demo sh -c "$probe"
assert_status 0
assert_stdout_contains 'run-empty'
assert_stdout_contains 'run-writable'
assert_stdout_contains 'scratch-writable'
assert_stdout_contains 'ssh-denied'
assert_stdout_contains 'root-writable'
# The lockdown profile restricts egress where the kernel can.
if grep -q 'cannot restrict network egress' "$TEST_DIR/stderr"; then
	assert_stdout_contains 'net-open'
	assert_stdout_contains 'udp-open'
else
	assert_stdout_contains 'net-denied'
	if grep -q 'UDP egress remains open' "$TEST_DIR/stderr"; then
		assert_stdout_contains 'udp-open'
	else
		assert_stdout_contains 'udp-denied'
	fi
fi

# --profile names any profile: the dev profile denies ~/.ssh, and keeps the project writable.
run_fyai view enter --profile dev demo sh -c "$probe"
assert_status 0
assert_stdout_contains 'run-empty'
assert_stdout_contains 'run-writable'
assert_stdout_contains 'scratch-writable'
assert_stdout_contains 'ssh-denied'
assert_stdout_contains 'root-writable'
if ! grep -q 'cannot restrict network egress' "$TEST_DIR/stderr"; then
	# Only the ports of the profile are open: the listener is not one of them.
	assert_stdout_contains 'net-denied'
fi

# When /tmp is also the view scratch, the private tmpfs holds its backing tree.
run_fyai --set view/scratch_dir=/tmp view enter --lockdown demo sh -ec '
	file=$(mktemp /tmp/fyai-view-XXXXXX)
	rm "$file"
	test -f renamed || test -d src
	touch view-scratch-check
	echo shared-scratch-ok'
assert_status 0
assert_stdout_contains 'shared-scratch-ok'

# A profile that is not defined stops the run, and it names the profile.
run_fyai view enter --profile nosuch demo true || true
assert_stdout_not_contains 'ssh'
grep -q "nosuch" "$TEST_DIR/stderr" || fail 'an unknown profile is not named'

# The changes stay in the view.
[ -f project/src/main.c ] || fail 'the view changed the project'

mock_stop
pass
