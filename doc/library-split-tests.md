# Test suite notes for the split into libraries

Companion of `library-split-sdd.md`. It records how the tests are built now,
what stops a test from moving with its library, and where each test goes.
The table of section 3 lists what is left.

## 1. How the tests are built now

- **Library tests** (`lib/libfyX/test/*.c`) link into one program for each
  library, `fyX_test`, with that library and the libraries that
  `tests/lib-groups.txt` lets it use. A test is `libfyX/<suite>/<name>`, with
  the label `libfyX`. `cmake/unit-tests.cmake` makes the programs. A tie to
  another part of the tree fails the build.
- **Unit tests of fyai** (`tests/fyai_*_test.c`) link into `fyai_test`, with
  every source of fyai. A test is `fyai/unit/<suite>/<name>`.
  Each test source has one `FYAI_TEST_ENTRY(suite, name, function)` line for
  each test.
- **Functional cases** (`tests/cases/*.sh`) drive the real `fyai` binary with
  `tests/harness.sh` and the mock server. They test the program and stay with
  fyai.
- **Checks of the tree:** `lib_edges`, `sink_only`, `ctx_accessor`,
  `case_lint` and `preflight`. They stay with fyai.
- **Others:** `tests/conformance` (WebSocket and HTTP server) and the MCP, ACP
  and SDK suites.

Run all with `cmake --build build --target parallel-test -j12`. ASAN uses
`build-asan`.

## 2. Rules for a library test

1. It includes headers of its library and of the libraries below it only.
2. It has no mutable static data. The run function holds a context for the
   test and passes it to each function; a callback gets it as its data.
3. It makes the real objects that it needs (diagnostics, loop, curl pump,
   builder) and releases them.

The shared harness is still in `tests/`: `fyai_test.h`,
`fyai_test_registry.[ch]`, `fyai_test_scratch.[ch]` and `fyai_test_main.c`.
The registry and the scratch records are static data there. A library that
leaves the tree needs a copy of the harness, or one home for it.

A test returns `FYAI_TEST_SKIP` when the host lacks what it needs (Landlock,
user namespaces, overlay, bubblewrap), and CTest lists it as skipped. The
tests of `libfysandbox` apply each confinement in a child, and keep their
files below the working directory, because `/tmp` is granted to every tool.

A test that needs an HTTP server uses `lib/libfynet/test/fyai_http_mock.[ch]`:
a scripted server on the loop of the test. The test programs of the libraries
that use `libfynet` link it, and so does `fyai_test`. The Python servers in
`tests/mock/` stay with the functional cases.

## 3. Unit tests still in `tests/`

| Test | Library | What is left |
| ---- | ------- | ------------ |
| `utils/close_fds_except` | `libfyutil` | `fyai_close_fds_range()` uses the host layer of fyai |
| `utils/ansi_text` | `libfyutil` or the Markdown UI | the functions use `libfymd4c` |

Some tests in `tests/` drive a library through fyai, and stay: `auth` (plan,
subscription and billing), `event_md` (a fenced Markdown stream),
`transport_cfg`, `transport_log` and `transport_xfer`.

All other unit tests in `tests/` are of fyai.

## 4. Coverage of the libraries by their own tests

Measure it with a `-DENABLE_COVERAGE=ON` tree:
`python3 -I tests/coverage.py build-cov --run [--lib libfyX] [--missing]`.
On Linux, with the library tests only:

| Library | Lines | Functions |
| ------- | ----- | --------- |
| `libfybuf` | 99% | 22/22 |
| `libfycmd` | 96% | 65/66 |
| `libfyschema` | 96% | 44/44 |
| `libfydiag` | 95% | 34/34 |
| `libfyutil` | 93% | 39/39 |
| `libfyauth` | 92% | 59/59 |
| `libfybroker` | 92% | 183/183 |
| `libfydiff` | 91% | 73/73 |
| `libfyev` | 91% | 134/134 |
| `libfynet` | 91% | 148/150 |
| `libfymcp` | 88% | 304/314 |
| `libfyrpc` | 88% | 134/134 |
| `libfysandbox` | 78% | 117/123 |
| `libfyview` | 77% | 345/358 |

Still not covered by a test of the library:

| Library | Gap |
| ------- | --- |
| `libfyauth` | the libsecret and macOS keychain stores (only `none` and keyctl run) |
| `libfymcp` | the server over a real channel (`mcp_server` calls `fyai_mcp_server_handle()`) |

The counts are of one Linux host. A test that skips there covers nothing.

### External specification suites

As in libfyaml, `cmake/spec-tests.cmake` pins each suite to a commit, fetches
it at configure time and adds a test for each of its files, with the label
`spec`. Configure with `-DENABLE_NETWORK=OFF` to leave them out.

| Suite | Tests | Library | Cases that pass |
| ----- | ----- | ------- | --------------- |
| JSON Schema Test Suite, draft 2020-12 | `spec/jsonschema/*` | `libfyschema` | 1496 of 1613 (Linux) |

`lib/libfyschema/test/spec/jsonschema-xfail.txt` lists each known failure. A
new failure fails its test, and so does a listed case that passes, so a fix
removes its lines. `fyai_schema_spec DIR FILE /dev/null --list` prints the
lines of a file.

## 5. Known intermittent and failing cases

See `potential-bugs.md` for the intermittent cases on Linux (entries 7 to 11, 13 and 14).
On macOS, `mcp_http_cancel`, `mcp_http_progress`, `mcp_http_resume` and
`nightly_mcp_sse_flood` fail with and without the split, and parallel runs of
the UI cases are noisy. Run a failed case alone before you blame a change, and
compare with a tree without the change.

Also intermittent on macOS: `monitor_source_route` times out on both trees,
`ui_mcp_stdio_interrupt` failed once on the base tree, and
`mcp_stdio_stubborn` failed once in a parallel run and passed alone.
`fleet_register_root` and `fleet_register` each failed once in a parallel run
and passed five times alone.
