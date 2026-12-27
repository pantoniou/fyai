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

## 4. Coverage that a library needs and does not have

The functional cases test some library behaviour only through fyai. A library
that leaves the tree needs its own test for each of these.

| Library | Tested only through fyai |
| ------- | ------------------------ |
| `libfysandbox` | a mount that a holder makes late; `filter_path` and confinement on macOS |
| `libfyauth` | the secret stores (no unit test calls a backend without fyai) |
| `libfycmd` | most parser rules (groups, rest and array arguments, negation), completion of options and groups, help |
| `libfymcp` | the server over a real channel; in the client: events, elicitation, tasks, stdio servers and the authorization code grant |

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
