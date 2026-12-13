#!/bin/bash
# SPDX-License-Identifier: MIT
# `fyai render` draws a file that is an image, found by its bytes: a PNG as it
# is, another type through the converter. A terminal with no graphics gets an
# error, not the bytes.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

printf '\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x04\x00\x00\x00\x03\x00\x08\x06\x00\x00\x00' \
    >"$TEST_DIR/picture"
printf 'GIF89a\x00\x04\x00\x03\x80\x00\x00\x00\x00\x00\xff\xff\xff\x3b' \
    >"$TEST_DIR/moving"
printf 'display:\n  markdown: true\n' >"$TEST_DIR/render.yaml"
mkfifo "$TEST_DIR/gate.fifo" || fail "cannot make the FIFO"
cat >"$TEST_DIR/convert.yaml" <<CONF
display:
  markdown: true
media:
  convert: "cat '$TEST_DIR/gate.fifo' '$TEST_DIR/picture'"
CONF

# run SHELL-LINE: it runs the line, then writes "finished", so that the capture
# holds every row of the image before the script ends.
run_image() {
    printf '%s\necho finished\n' "$1" >"$TEST_DIR/run.sh"
    pty_run "$TEST_DIR/pty.out" /bin/sh "$TEST_DIR/run.sh" <<PTY
rows: 40
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "\U0010EEEE"
exit:
  send: false
steps:
$2
  - wait: finished
PTY
}

# check: the capture holds one image, in one box, and no text of the file.
check() {
    "$PYTHON" -I - "$TEST_DIR/pty.out" "$TESTS_DIR" <<'CHECK' || fail "the image of $1 is wrong"
import sys
sys.path.insert(0, sys.argv[2])
from gfx_cells import check
data, images, cells = check(sys.argv[1])
if len(images) != 1:
    raise SystemExit("sent %r" % images)
(cols, rows), = images.values()
if sum(cells.values()) != cols * rows:
    raise SystemExit("%d placeholder cells, want one box" % sum(cells.values()))
if "PNG" in data or "GIF" in data:
    raise SystemExit("the bytes are written as text")
CHECK
}

# A PNG with no extension, from a file, and then from a pipe.
run_image "\"$FYAI_BIN\" --theme dark --config \"$TEST_DIR/render.yaml\" render \"$TEST_DIR/picture\"" \
    "  - wait-raw: \"_Ga=T,U=1,f=100,\""
check "a file"
run_image "\"$FYAI_BIN\" --theme dark --config \"$TEST_DIR/render.yaml\" render - <\"$TEST_DIR/picture\"" \
    "  - wait-raw: \"_Ga=T,U=1,f=100,\""
check "a pipe"

# A GIF goes through the converter, behind a placeholder, and then the PNG.
run_image "\"$FYAI_BIN\" --theme dark --config \"$TEST_DIR/convert.yaml\" render \"$TEST_DIR/moving\"" \
    "  - wait-raw: \"_Ga=T,U=1,f=24,\"
  - touch: gate.fifo
  - wait-raw: \"_Ga=T,U=1,f=100,\""
check "a converted file"

# An SVG and a page have no size until a converter makes a PNG of them, which
# the stand-in does. The converter is asked for the type of the document.
printf '<?xml version="1.0"?>\n<svg xmlns="http://www.w3.org/2000/svg" width="4" height="3"/>\n' \
    >"$TEST_DIR/vector"
printf '<!DOCTYPE html>\n<html><body><p>page</p></body></html>\n' \
    >"$TEST_DIR/page"
cat >"$TEST_DIR/doc.yaml" <<CONF
display:
  markdown: true
media:
  convert: "cat '$TEST_DIR/picture'"
CONF
for kind in vector page; do
    run_image "\"$FYAI_BIN\" --theme dark --config \"$TEST_DIR/doc.yaml\" render \"$TEST_DIR/$kind\"" \
        "  - wait-raw: \"_Ga=T,U=1,f=100,\""
    check "the $kind"
done

# The real converter of the built-in list, when one is installed.
if command -v convert >/dev/null || command -v magick >/dev/null ||
   command -v rsvg-convert >/dev/null; then
    run_image "\"$FYAI_BIN\" --theme dark --config \"$TEST_DIR/render.yaml\" render \"$TEST_DIR/vector\"" \
        "  - wait-raw: \"_Ga=T,U=1,f=100,\""
    check "a real SVG"
fi

# No converter: an error, and the source is not written.
cat >"$TEST_DIR/off.yaml" <<CONF
display:
  markdown: true
media:
  convert: "off"
CONF
pty_run "$TEST_DIR/off.out" "$FYAI_BIN" --theme dark --config "$TEST_DIR/off.yaml" \
    render "$TEST_DIR/vector" <<'PTY'
rows: 40
cols: 100
graphics: true
timeout: 30
wait_timeout: 15
ready: "no converter makes an image"
exit:
  status: 1
  send: false
steps:
  - wait: no converter makes an image
PTY

# A URL is refused unless media/render_network is on.
if "$FYAI_BIN" --config "$TEST_DIR/render.yaml" render https://example.invalid/ \
    >"$TEST_DIR/url.out" 2>&1; then
    fail "a URL was drawn without media/render_network"
fi
grep -q -e "--network" "$TEST_DIR/url.out" || fail "no hint for the URL"

# --network lifts the refusal: the next error is the missing terminal.
"$FYAI_BIN" --config "$TEST_DIR/render.yaml" render --network https://example.invalid/ \
    >"$TEST_DIR/url.out" 2>&1 || true
if grep -q -e "--network or" "$TEST_DIR/url.out"; then
    fail "--network did not allow the URL"
fi

# No graphics on the terminal: an error, and none of the bytes.
pty_run "$TEST_DIR/plain.out" "$FYAI_BIN" --theme dark --config "$TEST_DIR/render.yaml" \
    render "$TEST_DIR/picture" <<'PTY'
rows: 40
cols: 100
timeout: 30
wait_timeout: 15
ready: "does not draw images"
exit:
  status: 1
  send: false
steps:
  - wait: does not draw images
PTY
if grep -q '_Ga=T' "$TEST_DIR/plain.out"; then
    fail "graphics without support"
fi
