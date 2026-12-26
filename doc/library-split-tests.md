# Test suite notes for the split into libraries

Companion of `library-split-sdd.md`. It records how the tests are built now,
what stops a test from moving with its library, and where each test goes.
Measured at `dd5e7b1d` of the branch `devel` (after `libfyauth`), from the undefined
symbols of each test object against the groups of `tests/lib-groups.txt`.

## 1. How the tests are built now

- **Unit tests** (`tests/fyai_*_test.c`) link into one binary, `fyai_test`,
  with every source of fyai. CMake finds the `FYAI_TEST_ENTRY(suite, name,
  function)` lines and generates the registry. A test is
  `fyai/unit/<suite>/<name>`.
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

## 2. What stops a test from moving

1. **One binary.** A library needs a test program of its own that links only
   the library and the libraries below it. The registry generator has to become
   a function that each library project can call, or move to a shared file.
2. **`fyai_test_diag.h`.** It gives a test a fake `struct fyai_ctx` with the
   components of fyai. A test of a library must not use it. Most need only a
   diagnostics object and a loop.
3. **`fyai_auth_mock.h`.** A mock server and a `struct fyai_app`. The server
   part is general (event loop and HTTP server); the application part is not.
4. **Shared helpers.** `fyai_test.h` (assertions) and `fyai_test_scratch.[ch]`
   (scratch directories) have no tie to fyai. Each library needs both, so they
   need one home, for example `libfyutil/test/`.
5. **Generics flag.** A library test program needs `fyai_bool.h` forced into
   each file, as fyai has (`library-split-sdd.md`, section 4, rule 9).

The harness also never frees the components that it makes. That is correct for
a test process of one case, but a leak check would report it.

## 3. Where each unit test goes

"Ready" means that the test takes no symbol of fyai, apart from the harness.

| Test | Library | State | What is left |
| ---- | ------- | ----- | ------------ |
| `buf` | `libfybuf` | ready | |
| `diff` | `libfydiff` | ready | |
| `patch` | `libfydiff` | nearly | scratch directory helpers |
| `read` | `libfyutil` | nearly | scratch directory helpers; include `fyai_file.h` in place of `utils.h` |
| `diag` | `libfydiag` | nearly | `fyai_ctx_diag()` through the fake context |
| `event` | `libfyev` | partly | the fenced-stream cases are of the markdown code; `fyai_ctx_loop_abandon()` |
| `event_wait` | stays | | the wait queue and input events of fyai |
| `utils` | `libfyutil`, `libfyev` | divide | the functions are still in `core/utils.c` (P0.3 is not done) |
| `schema` | `libfyschema` | ready | one case makes an arena |
| `curl`, `httpd` | `libfynet` | nearly | replace the fake context with a loop and a sink |
| `ws` | `libfynet` | ready | |
| `jsonrpc` | `libfyrpc` | nearly | `fyai_jsonrpc_cfg()` and `fyai_host_peer_uid()` |
| `sandbox`, `macos/sandbox` | `libfysandbox` | ready | the denial cases are functional cases; section 4 |
| `scope` | stays | | the scope of an exchange is of fyai |
| `oauth` | `libfyauth` | nearly | replace the fake context; it needs a loop and a sink |
| `jose` | `libfyauth` | divide | the grant form cases use `fyai_mcp_grant` |
| `mcp_oauth_urls` | `libfyauth` | ready | |
| `auth` | divide | | ID token cases to `libfyauth`, base64 cases to `libfyutil`, the rest stays |
| `auth_cancel`, `cred`, `mcp_oauth`, `xfer_login` | stay | | policy of fyai |
| `cmdline` | `libfycmd` | ready | new, over a definitions document of its own |
| `cmd`, `complete_remote` | stay | | they test the definitions and providers of fyai; general parser cases can move to `cmdline` |
| `mcp_server` | `libfymcp` | ready | the channel records have no unit test |
| `mcp_elicit` | stays | | questions of fyai |
| `cas`, `ignore`, `manifest`, `project`, `view_fs`, `view_native`, `native_capture`, `wire` | `libfyview` | ready | `project` and `view_native` need scratch helpers |
| `transport`, `transport_ctl` | `libfybroker` | ready | |
| `transport_cfg`, `transport_client`, `transport_server` | `libfybroker` | partly | configuration and fake context of fyai; `transport_mock.c` moves with them |

All other unit tests are of fyai and stay.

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
