# SPDX-License-Identifier: MIT
# Record a session with `fyai --cast` for the player to replay.
"$FYAI_BIN" __pty-driver --env COLORTERM=truecolor --env TERM=xterm-256color \
	"$here/cast/inner.yaml" "$TEST_DIR/inner.out" \
	"$FYAI_BIN" -i --cast session.cast ||
	fail "the recorded session did not run"
