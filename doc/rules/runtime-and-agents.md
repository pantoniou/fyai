# Runtime: event loop, signals, tool jobs, and sub-agents

See `doc/exchange-scope.md`, `doc/apparmor-userns.md`, and
`doc/agent-fork-model.md` for full specifications.

## Event loop

Each invocation owns a single lazily initialized event loop shared by curl,
shell capture, tool jobs, MCP, readline, and OAuth.

- Every borrower must track its registered event-source pointers, clear them
  on retirement, unregister all sources on teardown, and make cleanup
  idempotent.
- A child process that forks without calling `exec` must immediately call
  `fyai_ctx_loop_abandon()` and `fyai_ctx_fork_disown()`. Loop abandonment
  must never call `epoll_ctl()` on the shared epoll fd.
- Never run a nested event loop inside an interactive callback. Synchronous
  loop wrappers are permitted only in standalone CLI commands, setup adapters,
  and isolated tests.
- Test event-loop changes both with and without object pooling
  (`FYAI_EVENT_NO_POOL`; pooling is disabled automatically under sanitizers).

## Signals

Register `SIGINT` with `fyai_event_interrupt_open()`, never `signalfd`; pumps
that observe an interrupt must call `fyai_event_interrupt_ack()`. `SIGALRM` is
reserved for the watchdog. `fyai_event_signal_owner()` is the sole mutable
global accessed by signal handlers; store all other handler state in
`struct fyai_loop`. Keep handlers strictly async-signal-safe—in particular,
the `SIGUSR2` diagnostic dump runs in signal context and must perform no heap
allocation, stdio, `tcgetattr()`, or blocking writes. Keep `SIGPIPE` blocked
in the parent, restore it before `exec`, and set `CURLOPT_NOSIGNAL` on curl
handles. Preserve completed tool steps on turn interruption, wrapped with
`fyai_with_diag()` / `fyai_report_diag()`.

## Tool jobs, shell capture, timeouts, and confinement

- **Child IPC and hygiene:** Forked tool children communicate over JSON-RPC on
  close-on-exec fds 3 and 4, never stdio (MCP servers and `fyai agent --rpc`
  retain stdio). Before `exec`, close all fds above stderr with
  `fyai_close_fds_from()` and strip credentials in the child with
  `fyai_env_sanitize()` (fail closed), applying configured `env` overrides
  afterward. Redirect stdin to `/dev/null` and call `setsid()` in the child;
  never call `setpgid()` from the parent.
- **Fork disowning:** A forked child retains configuration, arena, sink, and
  credentials, and drops all parent-owned live resources (processes, fds,
  timers, UI state—starting with the UI model) in `fyai_ctx_fork_disown()`.
  Register any newly added live state there.
- **Terminal sessions:** A child hosting a PTY session must terminate its
  managed program when its control channel closes. Terminal views answer
  terminal queries via `fyai_terminal_view_reply_cb()`.
- **Job lifecycle and reaping:** Populate job fields only after
  `fyai_tool_job_spawn()`, which zeroes the job struct. Terminate process
  trees with `fyai_event_add_child_terminate_group()`. Complete shell capture
  only when the direct child is reaped, not on pipe EOF.
- **Timeouts:** Arm per-job deadlines exclusively in the parent via
  `fyai_tool_job_submit()` and disarm them on completion; never install a
  second timer in the child. `max_timeout_ms` caps model-supplied timeouts
  only. Precedence: shell `timeout` -> `shell/timeout_ms`; agent `timeout` ->
  persona `timeout_ms` -> `agent/timeout_ms`. Pass the correct args object to
  `fyai_shell_timeout_requested()` (`timeout` vs. `action.timeout_ms`). Only
  the parent reports timeout expiration, using the standard result shape
  (native outcome `{type: timeout, timeout_ms}`) while preserving all captured
  output.
- **Collection order:** A turn collects the calls of a group in response
  order. Once a call and every call before it have ended, the turn collects
  that call, appends its result, and records it in the transcript while later
  calls continue to run. Use `fyai_tool_job_group_ready()` for a single call;
  `fyai_tool_job_group_done()` marks the end of the whole group, where the
  diff, interrupt check, and gate run. Because a sealed group notifies its
  owner each time additional calls complete, callbacks must handle a group
  that is not yet done.
- **Sandbox and exchange scope:** Change into `workdir` before applying
  confinement (exit code 125 if unreachable). Keep command admission distinct
  from filesystem confinement. Carve denied paths out of every granted tree or
  mask them with `sandbox_cover` mount namespaces (`doc/apparmor-userns.md`).
  Fail closed on network egress checks via `fyai_sandbox_net_restrictable()`.
  Attach tool processes to the exchange scope (`doc/exchange-scope.md`) via
  `fyai_scope_ensure()`, `fyai_scope_exchange()`, and `fyai_scope_pin()`.
  Never read a PID from inside a scope namespace, and never dereference
  `tc.args` after a tool call has executed.

## Sub-agents

`fyai_agent_run()` accepts `task`, `name`, and `description`. Each sub-agent
owns its persona, tools, conversation, curl handle, and output routing.

- **Naming and branches:** Sub-agent conversations live on child branches
  (for example, `main/agent:greeter`). Keep `fyai_branch_name_valid()` strict
  while `fyai_branch_name_ref_valid()` permits `agent:` segments. Reject
  duplicate names (never auto-append ordinals): refresh branches before
  checking, reserve the name before spawning, and copy it into the job after
  spawn.
- **Arena lifecycle:** Apply persona overrides after `fyai_arena_reopen()`,
  and reopen the arena before publishing.
- **Spawn paths:** On Linux, default sub-agent spawn execs
  `fyai agent --tool-child` (`doc/agent-fork-model.md`); `agent/spawn: fork`,
  transient runs, and pinned roots use the forked child path. Keep both paths
  functional and consistent.
- **Filesystem views:** Inside a view, pass the arena fd only to `fyai`
  (`fyai_fsview_arena_pass()`, `--view-arena-fd`) and drop it for all other
  children; never bind-mount `.fyai/` inside a view.
- **Context and personas:** `context: fork` starts at the parent branch head
  with persona instructions injected as a user instruction (never a second
  system prompt); `context: fresh` sends only the task. Expose only configured
  persona names and descriptions to the model. Resolve persona models in a
  scratch config while preserving user-specified `api_url` and `max_tokens`.
- **Display:** A sub-agent has no terminal and draws nothing. A client renders
  each direct sub-agent from its UI model (`doc/ui-model.md`); grandchildren
  report compact progress only. Do not give a sub-agent state that depends on
  a terminal of a client.
