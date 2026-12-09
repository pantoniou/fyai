#!/bin/bash
# SPDX-License-Identifier: MIT
# write_file takes base64 and writes the bytes, NUL included, and read_file
# reports a binary file by its type and dumps its bytes with format hex.
set -eu
. "$(dirname "$0")/../harness.sh"

fyai_test_setup

# A PNG signature cut short, two NUL bytes and a high byte.
run_fyai --set sandbox_profile=none tool write_file \
	'{"path": "d/a.bin", "encoding": "base64", "content": "iVBORw0KGgAA/w=="}'
assert_status 0
[ "$(od -An -tx1 -v d/a.bin | tr -d ' \n')" = 89504e470d0a1a0000ff ] ||
	fail "the bytes were not written"

# Text that is not base64 leaves the file as it was.
run_fyai --set sandbox_profile=none tool write_file \
	'{"path": "d/a.bin", "encoding": "base64", "content": "not base64!"}'
assert_stdout_contains "not base64"
[ "$(wc -c < d/a.bin)" -eq 10 ] || fail "a bad payload changed the file"

run_fyai --set sandbox_profile=none tool read_file '{"path": "d/a.bin"}'
assert_stdout_contains "binary file"
assert_stdout_contains "format=hex"

run_fyai --set sandbox_profile=none tool read_file \
	'{"path": "d/a.bin", "format": "hex"}'
assert_stdout_contains "89 50 4e 47 0d 0a 1a 00"
assert_stdout_contains "|.PNG......|"

run_fyai --set sandbox_profile=none tool read_file \
	'{"path": "d/a.bin", "format": "hex", "offset_bytes": 8}'
assert_stdout_contains "00000008"

# base64 is the inverse of the write: the windows of a read give the file back.
run_fyai --set sandbox_profile=none tool read_file \
	'{"path": "d/a.bin", "format": "base64"}'
assert_stdout_contains "iVBORw0KGgAA/w=="

# hex writes bytes too, with blanks between them.
run_fyai --set sandbox_profile=none tool write_file \
	'{"path": "d/b.bin", "encoding": "hex", "content": "00 ff 41\n42"}'
assert_status 0
[ "$(od -An -tx1 -v d/b.bin | tr -d ' \n')" = 00ff4142 ] ||
	fail "the hex bytes were not written"
run_fyai --set sandbox_profile=none tool write_file \
	'{"path": "d/b.bin", "encoding": "hex", "content": "abc"}'
assert_stdout_contains "not hex"
[ "$(wc -c < d/b.bin)" -eq 4 ] || fail "a bad hex payload changed the file"
pass
