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
| 3 | An installed `libfy*` library is used in place of the pin | build | Read | a build with the wrong version |
| 4 | All 0.x versions of three siblings have one SONAME | siblings | Read | a program can load a version that does not match |
| 5 | libfymd4c stops when its parent already has libfyts | libfymd4c | Seen | a build with a parent project fails |
| 7 | The completion popup can accept the first entry after Down | front | Reproduced | a wrong command is completed; a test fails now and then |
| 8 | A split session does not always exit | front | Reproduced | a program that does not end; a test fails now and then |
| 9 | `slash_midturn` fails now and then | front | Reproduced | a test fails now and then |
| 16 | fyai no longer labels a background daemon | tools | Read | a daemon can be stopped only by pid; the docs say by label |
| 18 | A curl transfer destroyed from a curl callback stays in the multi handle | libfynet | Read | a use after free, if the owner then frees the handle |
| 6 | A static fyai defines `libfyaml::libfyaml` a second time | build | Seen | a static build with a parent project fails |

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

### 16. fyai no longer labels a background daemon

`48f5b56b` made a `background` command a monitor of the invocation. That removed
the code that set `FYAI_DAEMON`, so a daemon has a label only when the program
sets the variable itself.

`lib/libfysandbox/fyai_orphan.h` (the comment of `fyai_orphan_label()`) and
`doc/exchange-scope.md` still tell of the label that fyai sets. `/kill` in
`doc/commands.md` offers the label.

Fix: correct the text, or remove the label support.

### 18. A curl transfer destroyed from a curl callback stays in the multi handle

`lib/libfynet/fyai_curl.c`, `fyai_curl_transfer_destroy()`. Found by reading
the code; no caller that does this is known.

curl refuses `curl_multi_remove_handle()` inside its callbacks. A cancel waits
for the callback to end, but a destroy frees the transfer at once, so nothing
removes the handle later.

## Fixed

### 17. A daemon with a large environment loses its label

Fixed by "libfysandbox: read the whole environment for a daemon label"
(`158e8aa0`). `fyai_orphan_label()` read only the first 4 KiB of the
environment. The test `libfysandbox/orphan/track_and_stop` fails without this.

### 1. A byte queue that never becomes empty grows without limit

Fixed by "libfybuf: give the consumed front back before the buffer grows".
`fyai_buf_reserve()` now moves the content of a queue to the front when the
consumed part is not smaller than the content. The test
`libfybuf/buf/a_queue_that_is_never_empty_stays_small` fails without this.
The move is now in `fyai_buf_queue_extend()`, and the test is
`libfybuf/queue/that_is_never_empty_stays_small`.

### 2. A TLS client on the loop can fail with "bad write retry"

Fixed by "libfynet: let the TLS client write from a moving buffer".
`fyai_tls_client_new()` now sets `SSL_MODE_ENABLE_PARTIAL_WRITE` and
`SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER`, as the server does. The test
`libfynet/wsc/writes_to_a_tls_server_that_does_not_read` fails without them.

### 15. `case_remote_oracle_terminal_inline` can fail under ASAN

It failed once in a parallel run of the ASAN tree and passed six times alone,
with no sanitizer report. The cause is not known.

## Not a bug

| Subject | Reason |
| ------- | ------ |
| A failed `if` leaks evaluated locations to `unevaluatedProperties` | It does not. Each subschema merges what it evaluated only when it passes. The annotations of an `if` that passes count, as draft 2020-12 says. |
| A cross build has no seccomp filter for UDP | The code handles it: `fyai_sandbox_udp_deniable()` returns false, and the policy then treats UDP as open. It is a limit of a cross build. |
| `fyai_fsview_hide_usable()` is declared twice | It is not. The second place, in `fyai_sandbox.h`, is a comment. |
