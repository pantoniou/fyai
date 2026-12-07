#!/bin/bash
# SPDX-License-Identifier: MIT
# Verify that the header and status rows of the input area each stay on one
# row in a narrow terminal: status clips at the right edge instead of wrapping,
# and the header does not show wrapped continuation text after padding. Test
# both inline and fullscreen modes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup
for screen in inline fullscreen; do
	pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" -k test-key --theme dark \
		--set display/markdown=true --set display/screen=$screen \
		--set 'display/prompt_top="the header row that is much longer than forty columns"' \
		--set 'display/prompt_bottom=" {model} · {provider} · a long tail of the status row"' \
		-m mock-model -i <<'PTY'
cols: 40
rows: 16
steps:
  - wait-screen: "mock-model"
    timeout: session
  - checkpoint: narrow.screen
  - type: /quit
PTY
	"$PYTHON" - "$TEST_DIR/narrow.screen" <<'PYEOF' ||
import sys
rows = [l[2:].rstrip("\n") for l in open(sys.argv[1]) if l.startswith("R|")]
header = [r for r in rows if "the header row" in r]
status = [r for r in rows if "mock-model" in r]
assert len(header) == 1 and header[0].rstrip() == \
    "  the header row that is much longer tha", (header, rows)
assert len(status) == 1 and status[0].rstrip().endswith("…"), (status, rows)
assert not any("status row" in r for r in rows), rows
PYEOF
		fail "$screen: a row of the input area wrapped"
done
pass
