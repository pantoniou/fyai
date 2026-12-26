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
- **Others:** `tests/conformance` (WebSocket and HTTP server),
  `tests/macos/sandbox_backend_test.c` (a program of its own, linked with two
  files of `libfysandbox`), and the MCP, ACP and SDK suites.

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

## 3. Unit tests still in `tests/`

| Test | Library | What is left |
| ---- | ------- | ------------ |
| `jose` | `libfyauth` | divide: the grant form cases use `fyai_mcp_grant` |
| `auth` | divide | ID token cases to `libfyauth`, base64 cases to `libfyutil` |
| `event` | `libfyev` | divide: the fenced-stream cases are of the markdown code |
| `utils` | `libfyutil`, `libfyev` | the functions are still in `core/utils.c` (P0.3) |
| `transport_cfg`, `transport_client`, `transport_server` | `libfybroker` | configuration and fake context of fyai; `transport_mock.c` moves with them |
| `macos/sandbox` | `libfysandbox` | a program of its own, not yet under the library |

All other unit tests in `tests/` are of fyai.

## 4. Coverage that a library needs and does not have

The functional cases test some library behaviour only through fyai. A library
that leaves the tree needs its own test for each of these.

| Library | Tested only through fyai |
| ------- | ------------------------ |
| `libfysandbox` | denial of the file system and of the network, the cover, the orphan sweep (`sandbox_*` cases) |
| `libfyauth` | the secret stores (no unit test calls a backend without fyai), discovery over HTTP |
| `libfycmd` | most parser rules (groups, rest and array arguments, negation), completion of options and groups, help |
| `libfymcp` | the server over a real channel |

## 5. Known intermittent and failing cases

See `potential-bugs.md` for the intermittent cases on Linux (entries 7 to 11, 13 and 14).
On macOS, `mcp_http_cancel`, `mcp_http_progress`, `mcp_http_resume` and
`nightly_mcp_sse_flood` fail with and without the split, and parallel runs of
the UI cases are noisy. Run a failed case alone before you blame a change, and
compare with a tree without the change.

Also intermittent on macOS: `monitor_source_route` times out on both trees,
`ui_mcp_stdio_interrupt` failed once on the base tree, and
`mcp_stdio_stubborn` failed once in a parallel run and passed alone.
