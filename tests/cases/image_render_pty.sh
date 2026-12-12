#!/bin/bash
# SPDX-License-Identifier: MIT
# `fyai render` draws the local images of a document on a terminal that draws
# kitty graphics. An image in text, in a fenced block, or with a scheme stays
# as its text.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

mkdir -p "$TEST_DIR/doc/img"
printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/doc/img/a shot.png"
cat >"$TEST_DIR/doc/page.md" <<'PAGE'
# Title

![first](img/a%20shot.png)

- ![listed](<img/a shot.png>)

> ![](img/a%20shot.png)

inline ![inside](img/a%20shot.png) text

```
![fenced](img/a%20shot.png)
```

![remote](https://example.com/x.png)

![missing](img/none.png)

<!--
![hidden](img/a%20shot.png)
-->

the end
PAGE

printf 'display:\n  markdown: true\n' >"$TEST_DIR/render.yaml"

# check WHAT: the capture holds one image in three boxes, and no others.
check() {
    "$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'CHECK' || fail "the images of $1 are wrong"
import sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
if list(images.values()) != [(54, 20)]:
    raise SystemExit("sent %r" % images)
if sum(cells.values()) != 3 * 54 * 20:
    raise SystemExit("%d placeholder cells, want three boxes" % sum(cells.values()))
for text in ("inside", "fenced", "remote", "missing", "hidden"):
    if (text in data) != (text != "hidden"):
        raise SystemExit("wrong text of %s" % text)
if "fyaimg" in data:
    raise SystemExit("a marker is left")
CHECK
}

# From a file.
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --theme dark --config "$TEST_DIR/render.yaml" render "$TEST_DIR/doc/page.md" <<'PTY'
rows: 100
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "the end"
exit:
  send: false
steps:
  - wait: the end
PTY
check "a file"

# From a pipe: the probe reads the terminal, not the input. The paths are
# relative to the working directory.
cat >"$TEST_DIR/pipe.sh" <<SH
cd "$TEST_DIR/doc" || exit 1
exec "$FYAI_BIN" --theme dark --config "$TEST_DIR/render.yaml" render - <page.md
SH
pty_run "$TEST_DIR/pty.out" /bin/sh "$TEST_DIR/pipe.sh" <<'PTY'
rows: 100
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "the end"
exit:
  send: false
steps:
  - wait: the end
PTY
check "a pipe"

# A converter makes the PNG of another type. The document shows with a
# placeholder while it runs.
printf 'GIF89a\x00\x04\x00\x03\x80\x00\x00\x00\x00\x00\xff\xff\xff\x3b' \
    >"$TEST_DIR/doc/shot.gif"
printf '![moving](shot.gif)\n\nthe end\n' >"$TEST_DIR/doc/gif.md"
mkfifo "$TEST_DIR/doc/gate.fifo" || fail "cannot make the FIFO"
cat >"$TEST_DIR/convert.yaml" <<CONF
display:
  markdown: true
media:
  convert: "cat '$TEST_DIR/doc/gate.fifo' '$TEST_DIR/doc/img/a shot.png'"
CONF
pty_run "$TEST_DIR/pty.out" "$FYAI_BIN" --theme dark \
    --config "$TEST_DIR/convert.yaml" \
    render "$TEST_DIR/doc/gif.md" <<'PTY'
rows: 40
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "the end"
exit:
  send: false
steps:
  - wait: the end
  - wait-raw: "_Ga=T,U=1,f=24,"
  - touch: doc/gate.fifo
  - wait-raw: "_Ga=T,U=1,f=100,"
PTY
grep -q '_Ga=T' "$TEST_DIR/pty.out" || fail "the converted image is not drawn"

# A terminal with no graphics, and an output that is no terminal, get text.
pty_run "$TEST_DIR/plain.out" "$FYAI_BIN" --theme dark --config "$TEST_DIR/render.yaml" render "$TEST_DIR/doc/page.md" <<'PTY'
rows: 80
cols: 100
timeout: 30
wait_timeout: 15
ready: "the end"
exit:
  send: false
steps:
  - wait: the end
PTY
if grep -q '_Ga=T' "$TEST_DIR/plain.out"; then
    fail "graphics without support"
fi
run_fyai render "$TEST_DIR/doc/page.md"
assert_status 0
assert_stdout_contains "first"

pass
