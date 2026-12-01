#!/bin/bash
# SPDX-License-Identifier: MIT
# The Python client library of event generators (python/fyai_source.py)
# against a fake project server: the attach and its answers, credits, acks and
# rejections, the tools of the generator, the attach again with its backoff
# and the resend after the cursor, and the same source over stdio.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
"$PYTHON" -I "$TESTS_DIR/fyai_source_test.py" >"$TEST_DIR/lib.out" 2>&1 ||
	fail "the library tests failed: $(tail -40 "$TEST_DIR/lib.out")"
