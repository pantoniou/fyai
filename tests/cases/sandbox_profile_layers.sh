#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that selecting a sandbox profile removes the layers of the session,
# also when the profile is the one already selected, and keeps a layer that
# only turns on the credential transport.
set -eu
. "$(dirname "$0")/../harness.sh"

FYAI_TMPDIR_BASE="$(dirname "$FYAI_BIN")"
fyai_test_setup
mock_start tool_diff.json
"$FYAI_BIN" branch create layered >/dev/null 2>&1 || fail 'no branch'
set_key() {
	"$FYAI_BIN" -b layered config set "$1" "$2" >/dev/null 2>&1 || fail "cannot set $1"
}
stored() {
	"$FYAI_BIN" -b layered config get "$1" 2>/dev/null | tr -d "' "
}
session() {
	set +e
	printf '%s\n' "$1" /exit | "$FYAI_BIN" -b layered -k test-key --color off \
		--set auth=api-key --set api=chat-completions --set display/stream=false \
		--set display/markdown=false --set api_url="$MOCK_URL/v1/chat/completions" \
		-m mock-model -i >"$TEST_DIR/out" 2>"$TEST_DIR/err"
	set -e
}
check() {
	[ "$(stored sandbox_profile)" = "$2" ] ||
		fail "$1: profile is $(stored sandbox_profile): $(cat "$TEST_DIR/out" "$TEST_DIR/err")"
	[ "$(stored sandbox_layer)" = "$3" ] ||
		fail "$1: layers are $(stored sandbox_layer): $(cat "$TEST_DIR/out" "$TEST_DIR/err")"
}

set_key sandbox_profile dev
set_key sandbox_layer '[ssh, registries]'
session '/session sandbox profile'
check 'listing the profiles' dev '[ssh,registries]'
session '/session sandbox profile build'
check 'another profile' build '[]'

set_key sandbox_layer '[ssh]'
session '/session sandbox profile build'
check 'the same profile' build '[]'

set_key sandbox_layer '[ssh]'
session '/session sandbox profile nosuch'
check 'a profile that does not exist' build '[ssh]'

session '/session sandbox profile none'
check 'no profile' none '[]'

if [ "$(uname -s)" = Linux ] && [ -z "${FYAI_TEST_TRANSPORT:-}" ]; then
	set_key sandbox_layer '[ssh, transport]'
	session '/session sandbox profile dev'
	check 'the transport layer' dev '[transport]'
fi

mock_stop 0
pass
