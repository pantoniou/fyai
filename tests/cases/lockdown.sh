#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify /session sandbox profile with the lockdown and none profiles: the profile
# and its view are stored, the credential transport is a key of its own, and
# /session shows the state. There are no preset commands.
set -eu
[ "$(uname -s)" = Linux ] || exit 77
# The level of this run is set by the environment under the transport gate.
[ -z "${FYAI_TEST_TRANSPORT:-}" ] || exit 77
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
# The scratch directory of a view must lie outside the project.
fyai_test_scratch
VIEW=no
unshare -Urnm true 2>/dev/null && VIEW=yes
mock_start tool_diff.json

session() {
	set +e
	printf '%s\n' "$@" | "$FYAI_BIN" -b lock -k test-key --color off \
		--set auth=api-key --set api=chat-completions --set display/stream=false --set tools=true \
		--set display/markdown=false --set api_url="$MOCK_URL/v1/chat/completions" \
		-m mock-model -i >"$TEST_DIR/out" 2>"$TEST_DIR/err"
	rc=$?
	set -e
}

stored() {
	"$FYAI_BIN" -b lock config get "$1" 2>/dev/null | tr -d "'"
}

[ "$(stored agent/transport_isolation)" != auto ] || fail 'the transport was on at the start'
"$FYAI_BIN" branch create lock >/dev/null 2>&1 || fail 'no branch'
# The user sets the views of sub-agents by hand.
"$FYAI_BIN" -b lock config set agent/isolation none >/dev/null 2>&1 || fail 'cannot set agent/isolation'

# The state before anything is set.
session '/session' '/exit'
[ "$rc" = 0 ] || fail "/session ended with status $rc: $(cat "$TEST_DIR/err")"
grep -qF 'credential transport: off' "$TEST_DIR/out" || fail "/session does not say the transport is off: $(cat "$TEST_DIR/out")"
grep -qF 'session view: none' "$TEST_DIR/out" || fail "/session names a view: $(cat "$TEST_DIR/out")"

# The lockdown profile is stored with its view. It does not set the transport.
session '/session sandbox profile lockdown' '/exit'
[ "$rc" = 0 ] || fail "lockdown ended with status $rc: $(cat "$TEST_DIR/err")"
[ "$(stored sandbox_profile)" = lockdown ] || fail 'the sandbox profile was not stored'
[ "$(stored agent/transport_isolation)" != auto ] || fail 'the profile turned the transport on'
[ "$(stored agent/isolation)" = none ] || fail 'the profile changed the views of sub-agents'
if [ "$VIEW" = yes ]; then
	[ "$(stored view/isolate_session)" = true ] || fail 'the view of the profile was not stored'
fi

# The next session follows the stored keys: the transport, and the view of the session.
"$FYAI_BIN" -b lock config set agent/transport_isolation auto >/dev/null 2>&1 || fail 'cannot set the transport'
session '/session' '/status' '/exit'
[ "$rc" = 0 ] || fail "the isolated session ended with status $rc: $(cat "$TEST_DIR/err")"
grep -qE 'credential transport: level-b' "$TEST_DIR/out" || fail "the session did not run with the transport: $(cat "$TEST_DIR/out" "$TEST_DIR/err")"
if [ "$VIEW" = yes ]; then
	grep -qF 'session view: session' "$TEST_DIR/out" || fail "the session did not run in its view: $(cat "$TEST_DIR/out")"
	grep -qE '^\| *View *\| *session' "$TEST_DIR/out" || fail "/status does not name the view: $(cat "$TEST_DIR/out")"
fi

"$FYAI_BIN" -b lock config set agent/transport_isolation none >/dev/null 2>&1 || fail 'cannot unset the transport'
"$FYAI_BIN" -b lock config set view/isolate_session false >/dev/null 2>&1 || fail 'cannot unset the view'

# The names of the former presets are not commands: they change nothing.
for word in yolo dev; do
	session "/session sandbox $word" '/exit'
	[ "$(stored sandbox_profile)" = lockdown ] || fail "/session sandbox $word changed the profile"
done

session '/session sandbox profile none' '/exit'
[ "$rc" = 0 ] || fail "the none profile ended with status $rc: $(cat "$TEST_DIR/err")"
[ "$(stored sandbox_profile)" = none ] || fail 'the none profile was not stored'
session '/session' '/exit'
grep -qF 'credential transport: off' "$TEST_DIR/out" || fail "the session has a transport: $(cat "$TEST_DIR/out")"
grep -qF 'session view: none' "$TEST_DIR/out" || fail "the session has a view: $(cat "$TEST_DIR/out")"

mock_stop 0
pass
