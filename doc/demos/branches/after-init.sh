# SPDX-License-Identifier: MIT
# Store a few turns on main and three branches that start from it.
demo_run() {
	"$FYAI_BIN" "$@" </dev/null >/dev/null 2>&1 || fail "fyai $*"
}
demo_run -b main "where does the scanner spend its time?"
demo_run -b main "add a SIMD fast path for plain scalars"
demo_run branch new feature/simd main
demo_run -b feature/simd "benchmark the fast path with AVX2"
demo_run -b feature/simd "port the fast path to NEON"
demo_run branch describe feature/simd "SIMD scanner fast paths"
demo_run branch new fix/utf8-bom main~1
demo_run -b fix/utf8-bom "reject a BOM in the middle of a stream"
demo_run branch new experiment/arena-gc main
demo_run -b experiment/arena-gc "make the arena collector walk only reachable roots"
