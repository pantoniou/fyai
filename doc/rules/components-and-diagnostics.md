# Components and diagnostics

See `doc/source-layout.md` for per-file ownership and
`doc/context-components.md` for `struct fyai_app` dependency ordering.

## Shared components and platform backends

- `struct fyai_app` (`src/core/fyai_app.c`) owns all shared components in
  initialization order; `main()` allocates it and every subsystem borrows from
  it. The context is `app->ctx`, with components exposed as `ctx->NAME`
  (`arena`, `transient`, `link`, `loop`, `cred`, `out`, `uistores`, `screen`,
  and so on).
- **Context accessors:** Single-instance components embedded in
  `struct fyai_app` recover the context with `container_of()` (for example,
  `fyai_cred_ctx()`). Multi-instance objects attached to a context store a
  back-pointer exposed via a `NAME_ctx()` helper defined beside the struct;
  assign the field only at creation and never read it directly elsewhere
  (`tests/ctx-accessor.sh`).
- **Single implementation per primitive:** Do not duplicate core
  infrastructure. Reuse `struct fyai_buf` (`fyai_buf.c`) for byte buffers,
  `fyai_httpd.c` for all HTTP listeners (including the mock provider),
  `fyai_net.c` for sockets, `fyai_wsc` for event-loop WebSocket clients, and
  `fyai_cred.c` for all credential refreshes.
- **OS backends:** Place platform-specific code in `*_linux.c`, `*_macos.c`,
  or `*_none.c` under the host, sandbox, fsview, project-capture, and
  blob-store components. Gate behavior on capability checks (such as
  `fyai_memfd_available()`), never on platform names.
- **Embedded documents:** Load large embedded YAML/JSON documents via
  `fyai_image_load()`, keeping text parsing as the fallback
  (`doc/embedded-images.md`).

## State machines

- **Model lifecycles as a state machine, not as flags.** A component whose
  behaviour depends on where it has got to (a stream, an OAuth login, a
  resume report) has one `enum NAME_state` field, and each event is a function
  that switches on the state. Do not combine booleans such as `enabled`,
  `sent` or `signalled`: they allow combinations that mean nothing, and each
  reader has to rediscover which ones are reachable.
- Name the states for what is true in them, make the terminal state absorbing
  (no event leaves it), and expose a `NAME_state()` reader for tests.
- Write the transition table in a comment above the event functions, and give
  each transition a test. A failed action leaves the state unchanged, so the
  next event retries it.
- Reference examples: `fyai_stream_state`, `fyai_oauth_state`,
  `fyai_resume_state` (`src/front/fyai_resume_report.h`).

## Diagnostics and tracing

- Collect errors in `cfg->diag` and drain them only at turn, verb, and
  slash-command boundaries. Define `FYAI_MODULE` once per `.c` file instead of
  hard-coding prefixes in messages.
- **First-error-is-cause:** The first recorded error is the root cause; later
  errors are demoted until the collector is drained or reset. Any failing path
  must record its concrete cause at the failure site rather than a generic
  "failed" message. Call `fyai_diag_reset()` after recovering from an error.
- **Sub-agent diagnostics:** Callers tag diagnostics for parallel sub-agents
  (copying agent names before `fyai_arena_reopen()`). Forked children return
  collected diagnostics with `fyai_diag_take_generic()`, and the parent adopts
  them via `fyai_diag_adopt()` with a prefix (`[main/agent:greeter] reason`),
  preserving existing diagnostics. If a child exits abnormally with no
  diagnostics, the parent emits a single diagnostic describing its exit status.
- Format diagnostics non-destructively with `fyai_diag_string()`.
- The diagnostic sink owns a dedicated builder and file descriptor, isolated
  from the rendering sink. Never route normal output to the diagnostic sink.
- Parse provider JSON with `FYOPPF_COLLECT_DIAG` and surface parse errors via
  `parse_diag_text()`.
- **Ignored return values:** Cast to `(void)` only for cleanup calls, callees
  that already recorded a diagnostic, or non-status return values. Content
  failures must reach the user; display failures log a warning through a
  per-component wrapper at most once per loop iteration. Dropped user input
  must be reported.
- Report resource allocation and setup failures (memory, builders, surfaces,
  requests, connections) with `fyai_error_check()`, naming the resource that
  failed.
- **Helpers:** A library reports through the helpers of its `fy<lib>_diag.h`
  (`fynet_error_check()`, `fyrpc_conn_warning()`, `fymcp_server_error()`). A
  component with a sink of its own defines the same beside its structure
  (`fyai_cred_error_check()`). Each trace kind has one helper in
  `src/core/fyai_trace.h` (`fyai_spawn_trace()`); add a helper for a new kind
  and do not call `fyai_diag_tracef()` directly.
- **Tracing:** `$FYAI_TRACE` (`1`, `on`, or a file path) and
  `$FYAI_TRACE_LEVEL` write one line per record using a single atomic
  `write(2)` to an append-only, close-on-exec, high-numbered fd. Call
  `fyai_diag_trace_reopen()` after closing fds; log with
  `fyai_diag_trace_tag()` and `fyai_diag_tracef()`. Tracing failures are
  silent.
