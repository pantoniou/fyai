# Potential bugs

Defects that were found while other work was done, and that are not fixed. Add
an entry when you find one, and correct it when you learn more.

Status of an entry:

- **Reproduced**: a test or a small program shows it. The entry says how.
- **Seen**: it occurred in a build or a run.
- **Read**: found by reading the code only. It can be wrong.

When a fix lands, move the entry to "Fixed" with its commit. When an entry is
wrong, move it to "Not a bug" with the reason, so that nobody looks again.
Line numbers are those of the revision that the entry names.

## Open

| # | Subject | Area | Status | Effect today |
| - | ------- | ---- | ------ | ------------ |
| 1 | A byte queue that never becomes empty grows without limit | core, net | Reproduced in the buffer | memory of a busy connection |
| 2 | A TLS client on the loop can fail with "bad write retry" | net | Reproduced in OpenSSL | none: only tests use this client |
| 3 | An installed `libfy*` library is used in place of the pin | build | Read | a build with the wrong version |
| 4 | All 0.x versions of three siblings have one SONAME | siblings | Read | a program can load a version that does not match |
| 5 | libfymd4c stops when its parent already has libfyts | libfymd4c | Seen | a build with a parent project fails |
| 7 | The completion popup can accept the first entry after Down | front | Reproduced | a wrong command is completed; a test fails now and then |
| 8 | A split session does not always exit | front | Reproduced | a program that does not end; a test fails now and then |
| 9 | `slash_midturn` fails now and then | front | Reproduced | a test fails now and then |
| 6 | A static fyai defines `libfyaml::libfyaml` a second time | build | Seen | a static build with a parent project fails |

### 1. A byte queue that never becomes empty grows without limit

`src/core/fyai_buf.c`, `6c7f2ad2`.

`fyai_buf_consume()` gives the space at the front back only when the buffer
becomes empty, and `fyai_buf_reserve()` does not move the content to the front.

A small program kept one byte in the buffer, and 100000 times appended 1000
bytes and consumed 1000. One byte was pending after each step, and the
allocation grew to 128 MiB.

The limits of the queues do not stop this. `max_output` in `fyai_httpd.c` and
`fyai_ws_client.c`, and `FYAI_RELAY_PENDING_MAX` in `fyai_terminal_session.c`,
compare `fyai_buf_pending()`, which does not count the space at the front. A
peer that reads slowly but steadily can thus hold much more memory than the
limit. This was not reproduced with a real connection.

Fix: when `fyai_buf_reserve()` needs space and `off` is not zero, move the
content to the front first. Check the callers that keep a pointer into the
buffer over an append. This is patch B0 of `doc/library-split-sdd.md`, section
9.3. The queue type of section 3.3 is the later form.

### 2. A TLS client on the loop can fail with "bad write retry"

`src/remote/fyai_remote_tls.c:385`, `6c7f2ad2`.

The TLS context of the server sets `SSL_MODE_ENABLE_PARTIAL_WRITE` and
`SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER`. That of the client sets neither. When
`SSL_write()` returns `SSL_ERROR_WANT_WRITE`, OpenSSL then wants the next try
from the same address. `fyai_netio_flush()` writes from the output buffer, which
can move when `wsc_queue()` appends to it. The connection then ends with `EIO`.

A small program with a full BIO pair and a buffer that moved gives "bad write
retry" without the modes, and goes on correctly with them. It used OpenSSL
only, not the code of fyai.

Only `fyai_wsc_open()` has this pattern, and today only
`tests/fyai_httpd_test.c` calls it. The client that `remote relay` uses,
`fyai_ws_client_open()`, sends each frame from one buffer that does not move.

Fix: set the two modes in `fyai_tls_client_new()`, before the client on the loop
gets a user. Add a test with a server that does not read. Patch N0, section 9.4.

### 3. An installed libfy* library is used in place of the pin

`cmake/FyDeps.cmake:93`, `6c7f2ad2`.

`fyai_fy_dep()` calls `find_package(NAME QUIET)` with no version, and uses the
pinned revision only when no package is found. An old installed copy is used
without a message.

Fix: give a minimum version, and print which copy is used. Patch W5, section 9.1.

### 4. All 0.x versions of three siblings have one SONAME

libfypalette, libfytimui, libfyvterm.

They use the major version as `SOVERSION`, so each 0.x is `.so.0`, though the
interface can change between them. With entry 3, a program can be built with
one version and load another.

Fix: use `0.MINOR` as `SOVERSION`, and `SameMinorVersion` for the package, until
version 1.0. Patch W6, section 9.1.

### 5. libfymd4c stops when its parent already has libfyts

`CMakeLists.txt` of libfymd4c, `f5da8a76`, the `auto` mode of
`MD4C_FYTS_PROVIDER`.

It looks for an installed libfyts and does not test for a target of the parent
first. When both exist, CMake stops with "Some (but not all) targets in this
export set were already defined".

To see it: install libfyts, and add libfyts and then libfymd4c with
`add_subdirectory()` in one project.

Fix: test for the target before `find_package()`. Patch W2, section 9.1.

### 6. A static fyai defines libfyaml::libfyaml a second time

`CMakeLists.txt:205` and `:236`, `6c7f2ad2`.

The block that finds libfyaml does not test for a target of a parent project.
With `FYAI_MOSTLY_STATIC`, `add_library()` stops, because the target exists.

Fix: patch W1 of `doc/library-split-sdd.md`, section 9.1. It was tried, and the
static build then links and starts.

### 7. The completion popup can accept the first entry after Down

`tests/cases/ui_completion_auto.sh`, `819530ee`.

The case types `/bra` with automatic completion, sends Down and then Enter, and
expects `/branches`. Now and then it gets the subcommands of `/branch`, the
first entry, and fails at step 10. It was seen in parallel runs of the suite.

To see it: run the case many times, 48 at a time. It failed 5 times in 960
runs. Sending both keys in one write does not make it fail, so the cause is not
known. A completion that is computed again between the two keys, which resets
the selection, is a guess that was not checked.

### 8. A split session does not always exit

`tests/cases/split_tile.sh`, `eae5f5f5`.

After `/split` the case leaves the session, and now and then the driver reports
"the program did not exit". To see it: run the case many times, 24 at a time.
It failed 4 times in 600 runs. The cause was not looked at.

### 9. `slash_midturn` fails now and then

`tests/cases/slash_midturn.sh`, `678da08e`.

To see it: run the case many times, 24 at a time. It failed 2 times in 400
runs. The cause was not looked at.

### 10. `split_worker_asked` failed one time

`tests/cases/split_worker_asked.sh`, `949bf020`.

It failed once in a parallel run of the suite. 10 serial runs and 20 parallel
runs then passed. The cause was not looked at.

### 11. `ui_tool_diff_live` failed one time

`tests/cases/ui_tool_diff_live.sh`, in the work tree of the `libfycmd` move.

It failed once in a parallel run of the suite. 30 parallel repeats then passed.
The cause was not looked at.

### 12. Completion does not see `--no-NAME`

`lib/libfycmd/fyai_cmdcomplete.c`, `complete_args()`. Found by reading the code;
it was not run.

The parser takes `--no-NAME` for a boolean with `x-fy-negate`. The scan of
completion matches only `--NAME`, so after `--no-NAME` it still offers
`--NAME`.

### 13. `claude_code_faults` failed one time

`tests/cases/claude_code_faults.sh`, in the work tree of the `libfyview` move,
with AddressSanitizer.

It failed once in a parallel run, with no sanitizer report. 3 runs alone then
passed. The cause was not looked at.

### 14. `ui_completion_auto` fails in parallel runs

`tests/cases/ui_completion_auto.sh`, in the work tree of the MCP host
operations. The case configures no MCP server.

It failed once in a parallel run of the suite, and in parallel repeats of the
`ui_completion` cases. 8 runs alone then passed. The cause was not looked at.

## Fixed

None yet.

## Not a bug

| Subject | Reason |
| ------- | ------ |
| A cross build has no seccomp filter for UDP | The code handles it: `fyai_sandbox_udp_deniable()` returns false, and the policy then treats UDP as open. It is a limit of a cross build. |
| `fyai_fsview_hide_usable()` is declared twice | It is not. The second place, in `fyai_sandbox.h`, is a comment. |
