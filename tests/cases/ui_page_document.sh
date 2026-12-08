#!/bin/bash
# SPDX-License-Identifier: MIT
# display/page names the file of a page document. A file that loads draws the
# page, and /page names it and shows the state of the frame. A file that does
# not load is not used: the session says why, and the embedded document draws
# the page.
set -eu
. "$(dirname "$0")/../harness.sh"

DOCS=$(mktemp -d)
fyai_test_on_exit 'rm -rf "$DOCS"'

"$PYTHON" - "$TESTS_DIR/../data/page.yaml" "$DOCS" <<'PY' || fail "cannot write the page documents"
import sys

src, out = sys.argv[1], sys.argv[2]
s = open(src).read()
header = '\n        - slot: { id: header, rows: 1 }\n'
if s.count(header) != 1:
    raise SystemExit("the header slot of data/page.yaml moved")
open(out + "/good.yaml", "w").write(
    s.replace(header, '\n        - row:\n            - text: "CUSTOM-PAGE"' +
              header))
# Both answer modes bind Escape before their body.
keys = '            Escape: ask.dismiss\n          body:\n'
if s.count(keys) != 2:
    raise SystemExit("the keys of the ask_text case moved")
# The unknown action is in ask_text, a case that is not showing.
at = s.index(keys, s.index("        ask_text:"))
open(out + "/bad.yaml", "w").write(
    s[:at] + '            Escape: ask.dismiss\n            x: no-such-action\n'
    '          body:\n' + s[at + len(keys):])
PY

page()
{
    name=$1
    fyai_test_setup
    # A short path: the session cuts a long message at the edge of the screen.
    cp "$DOCS/$name.yaml" page.yaml
    driver=0
    FYAI_TRACE="$TEST_DIR/trace.log" \
    pty_run "$TEST_DIR/pty.out" \
        "$FYAI_BIN" -k test-key --theme dark \
        --set display/markdown=true --set display/command_output=transcript \
        --set display/page=page.yaml -m mock-model -i <<'PTY' ||
cols: 100
rows: 40
timeout: 20
wait_timeout: 10
steps:
  - type: "/page"
  - wait-screen: Regions
    timeout: session
PTY
        driver=$?
    if grep -a -q "needs a libfytimui" "$TEST_DIR/pty.out" \
            "$TEST_DIR/trace.log" 2>/dev/null; then
        skip "this build has no page support"
    fi
    if [ "$driver" -ne 0 ]; then
        tail -c 2000 "$TEST_DIR/pty.out" >&2
        fail "/page did not report the page with the $name document"
    fi
}

# What the screen showed, from the recording: text that the renderer drew
# over still counts, and text that only reached the byte stream does not.
page good
cast_grep "CUSTOM-PAGE"
cast_grep "The document is the file of"
cast_grep "page.yaml"
cast_grep "State"
cast_grep_not "is not used"

page bad
cast_grep "display/page is not used"
cast_grep "no-such-action"
cast_grep "The document is the embedded"
cast_grep_not "CUSTOM-PAGE"

pass
