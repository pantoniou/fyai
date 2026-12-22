# Testing rules

See `doc/pty-driver.md` for PTY script syntax and `doc/mock-provider.md` for
mock provider scenarios.

- **ASAN:** Run the full functional test suite under ASAN whenever changing
  parsers, storage, tools, event-loop code, or YAML handling.
  `FYAI_TIMEOUT_SCALE` scales failure deadlines only, never test pacing.
- **Build trees outside `/tmp`:** Put every build tree (`build`, `build-asan`,
  or a baseline worktree build) inside or beside the project, never under
  `/tmp`. The sandbox mounts a private tmpfs on `/tmp`, hiding binaries and
  helpers placed there and causing unrelated sandbox test failures.
- **No in-source builds:** Never run `cmake .`, `make` or `ctest` in the
  project root. It litters the root with `CMakeCache.txt`, `CMakeFiles/`,
  `compile_commands.json`, `embedded_*.inc`, binaries and `Testing/`, which
  show up as huge diffs in a view. Build with `ninja` in `build/` or
  `build-asan/` and run `ctest --test-dir build`. Do not hide root output
  with `.gitignore`; do not generate it. Write `/cast` recordings elsewhere.
- **Unit tests:** The unit test binary links production sources directly
  (everything except `main.c`) with no stubs. Register tests with
  `FYAI_TEST_ENTRY(suite, name, entry)` in `tests/fyai_*_test.c`.
- **Hermetic functional tests:** Bind only to localhost and isolate `HOME` and
  `XDG_*`. Scope process checks to the test run; never `pkill` a global
  pattern. Tests that kill `fyai` must clean up every child process they
  recorded.
- **PTY driver scripts:** Write PTY functional tests as YAML scripts executed
  by `fyai __pty-driver` via `pty_run` (`doc/pty-driver.md`); do not use
  `FYAI_PTY_*` environment variables (`tests/case-lint.sh`). Synchronize on
  rendered screen state (`wait-screen`, `wait-row`, `wait-gone`,
  `wait-repaint`, `wait-copy`, `frame`), never raw byte streams. Batch a
  no-op key with the following key in a single `write`. Drivers must drain the
  PTY continuously for the entire run and answer `DA1` queries.
- **No sleep-based pacing:** Never synchronize tests with `sleep` or scenario
  `delay` (except when explicitly testing a wait/timeout). Synchronize on
  state instead: `wait-file` on `served`, `mock_watch` + `wait_requests N`,
  FIFOs outside the project tree, `tests/wait_exit.py`, mock `wait_for:`
  markers (failing on `stream-wait-failed`), and `match` predicates for reply
  selection.
- **Flake check:** Before pushing any PTY or timing-sensitive change, run
  `ctest --test-dir build -j96 --repeat until-fail:5`. Fix ordering races
  rather than inflating timeouts.
- **Static link verification:** `FYAI_MOSTLY_STATIC` allows only `libc`,
  `libm`, and the dynamic loader in `ldd`; `FYAI_MUSL_STATIC` must produce a
  non-dynamic executable; `FYAI_STATIC` is the legacy alias.
- **Terminal cell oracles:** Whenever correctness depends on terminal cells,
  wrapping, cursor position, fill, or SGR attributes, write a dedicated CTest
  case using `libfyvterm`: compare two `struct fyvt_screen` instances (direct
  `libfymd4c` output vs. the `libfytimui` path) using
  `fyvt_screen_convert_color_to_rgb()` and `fyvt_color_is_equal()`, never
  `memcmp()`. Verify the test fails before the fix, and run both `libfytimui`
  and `fyai` test suites.
- **MCP conformance:** the official suite is optional and off by default. It
  needs node 22 or later, and the network for its first run.

  ```sh
  cmake -S . -B build -DFYAI_MCP_CONFORMANCE=ON -DFYAI_NODE=/path/to/node
  ctest --test-dir build -L conformance
  ```

  Run it for a change of the MCP client, its transport or its OAuth code.
  `tests/conformance/client.py` is the client under test: it runs one fyai
  turn and plays the model. The version is pinned by
  `tests/conformance/package-lock.json`; change `package.json`, then
  `npm install --package-lock-only --ignore-scripts` there to move it.
