#!/bin/bash
# SPDX-License-Identifier: MIT
# A host without namespace covers gives no advice for them: no report that the
# arena cannot be hidden, and no AppArmor, bubblewrap or Landlock fix. Seatbelt
# denies the arena itself, and it cannot restrict network ports.
set -eu
[ "$(uname -s)" = Darwin ] || exit 77
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
unset FYAI_TEST_NO_HOST_WARNINGS

printf 'sandbox_profile: dev\n' >"$TEST_DIR/dev.yaml"
run_fyai -k test-key --color off --config "$TEST_DIR/dev.yaml" \
	tool shell '{"command": "echo tool-ran"}'
assert_status 0
assert_stdout_contains tool-ran
assert_stderr_contains "TCP egress remains open; the macOS sandbox does not restrict network ports"
for word in 'hide the project arena' AppArmor apparmor bubblewrap Ubuntu Landlock 'user namespaces'; do
	! grep -q "$word" "$TEST_DIR/stderr" || fail "advice for another host: $word"
done

pass
