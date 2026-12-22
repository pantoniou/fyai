#!/bin/bash
# SPDX-License-Identifier: MIT
# The MCP conformance suite against fyai as the client. It is not part of the
# test suite unless the build has -DFYAI_MCP_CONFORMANCE=ON.
#
# usage: run.sh install         fetch the pinned suite (needs the network)
#        run.sh REVISION        every client scenario of a spec revision
#        run.sh extensions      every client scenario of an extension
#
# FYAI_BIN names fyai, CONFORMANCE_DIR the directory of the fetched suite and
# NODE a node of version 22 or later. Exit 77 when there is no such node.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
: "${CONFORMANCE_DIR:?}" "${NODE:=node}"
scale=${FYAI_TIMEOUT_SCALE_DEFAULT:-1}

node=$(command -v "$NODE") || { echo "skip: no node"; exit 77; }
major=$("$node" -p 'process.versions.node.split(".")[0]')
[ "$major" -ge 22 ] || { echo "skip: node $major is older than 22"; exit 77; }
PATH="$(dirname "$node"):$PATH"
suite="$CONFORMANCE_DIR/node_modules/.bin/conformance"

# Third-party code gets none of the environment of the user.
clean() {
	env -i PATH="$PATH" HOME="$CONFORMANCE_DIR/home" \
		FYAI_BIN="${FYAI_BIN:-}" \
		FYAI_CONFORMANCE_TIMEOUT=$((25 * scale)) \
		${ASAN_OPTIONS:+ASAN_OPTIONS="$ASAN_OPTIONS"} \
		${UBSAN_OPTIONS:+UBSAN_OPTIONS="$UBSAN_OPTIONS"} "$@"
}

if [ "$1" = install ]; then
	mkdir -p "$CONFORMANCE_DIR/home"
	if cmp -s "$here/package-lock.json" "$CONFORMANCE_DIR/installed.json"
	then
		exit 0
	fi
	command -v npm >/dev/null || { echo "skip: no npm"; exit 77; }
	cp "$here/package.json" "$here/package-lock.json" "$CONFORMANCE_DIR/"
	cd "$CONFORMANCE_DIR"
	clean npm ci --ignore-scripts --no-audit --no-fund
	cp package-lock.json installed.json
	exit 0
fi

[ -x "$suite" ] || { echo "skip: the suite is not installed"; exit 77; }
client="python3 -I $here/client.py"
results="$CONFORMANCE_DIR/results/$1"
rm -rf "$results"
mkdir -p "$results"
cd "$results"

# run ARGUMENTS...: the client scenarios that the arguments select.
run() {
	clean "$suite" client --command "$client" \
		--timeout $((30000 * scale)) -o "$results" "$@"
}

# The suite runs of a revision leave the extensions out: name each of them.
if [ "$1" = extensions ]; then
	names=$(clean "$suite" list --client |
		sed -n 's/^  - \([^ ]*\) \[extension\]$/\1/p')
	[ -n "$names" ] || { echo "no extension scenario is listed"; exit 1; }
	status=0
	for scenario in $names; do
		run --scenario "$scenario" || status=1
	done
	exit $status
fi
run --suite all --spec-version "$1"
