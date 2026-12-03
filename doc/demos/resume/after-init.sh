# SPDX-License-Identifier: MIT
# Three earlier sessions that started in this directory.
demo_run() {
	"$FYAI_BIN" "$@" </dev/null >/dev/null 2>&1 || fail "fyai $*"
}
demo_session() {
	local name="$1" title="$2"

	shift 2
	demo_run branch new "session/$name" main
	demo_run branch describe "session/$name" "$title"
	for prompt in "$@"; do
		demo_run -b "session/$name" "$prompt"
	done
}
demo_session 20261128T091502 "block scalars in the emitter" \
	"why does the emitter pick a literal block here?"
demo_session 20261201T143010 "fy-tool dump options" \
	"add --width and --indent to fy-tool --dump"
demo_session 20261202T101744 "UTF-8 overlong forms" \
	"reject overlong UTF-8 forms in the decoder" \
	"is the table version faster?"
demo_session 20261203T082233 "CMake package export" \
	"export a CMake package with the reflection flag"
