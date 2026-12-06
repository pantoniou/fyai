# CLAUDE.md

Developer guide for modifying this repository. Subsystem rules live under
`doc/rules/`, file ownership is in `doc/source-layout.md`, and complete
terminal UI rules are in `doc/terminal-ui-rules.md`. Read the relevant
document before editing a subsystem.

## Architecture invariants

`fyai` is a stateless AI agent harness written in C. Each CLI invocation runs
one command or one complete model/tool loop, commits canonical state
atomically, and exits. `fyai serve` hosts remote and background invocations
without holding canonical state of its own.

- **No resident state.** Do not introduce background daemons or hidden
  in-process state; server workers commit directly to the arena just like
  local invocations.
- **Immutable content-addressed store.** Persist structured state in libfyaml
  arenas under `.fyai/`. Write content-addressed blobs and filesystem view
  manifests before publishing arena references; never mutate published files
  in place or relocate an arena during normal operation.
- **Native libfyaml generics.** Use `fy_generic` as the internal data model;
  never construct JSON by hand. Emit compact JSON only at provider boundaries
  (`FYOPEF_MODE_JSON`). Prefer `fy_castp(&v, "")` over `fy_cast(v, "")`
  because short strings live inline in the generic value. Never nest
  `fy_mapping()`, `fy_sequence()`, `fy_assoc()`, or `fy_get()` more than one
  level deep.
- **No literal credentials in state.** Reject raw API keys at every
  configuration entry point; store environment-variable or keyring references
  only.

## Source layout

Sources are organized by component under `src/` (every subdirectory is on the
include path): `core/`, `loop/`, `store/`, `auth/`, `provider/`, `net/`,
`transport/`, `remote/`, `mcp/`, `tools/`, `sandbox/`, `host/`, `front/`, and
`cmd/`.

- `struct fyai_app` owns shared components in dependency order; access them
  via `ctx->NAME` and typed `NAME_ctx()` helpers (`tests/ctx-accessor.sh`).
- Reuse existing core primitives (`fyai_buf`, `fyai_httpd`, `fyai_net`,
  `fyai_wsc`, `fyai_cred`). Isolate OS-specific code in `*_linux.c`,
  `*_macos.c`, and `*_none.c` backends and gate behavior on capability checks
  rather than platform names.
- Define commands once in `data/commands.yaml` (run `ninja docs-commands`
  after edits); define model tools in `data/tools.yaml` and
  `struct fyai_tool_def`.
- Route all user-visible output through `src/front/fyai_sink.c`
  (`tests/sink-only.sh`).

## Subsystem rules

Read the corresponding guide before modifying any of these areas:

| Area | Rules | Design docs |
| :--- | :--- | :--- |
| Generics, lifetimes, short forms, empty strings | `doc/rules/data-model.md` | — |
| Shared components, accessors, diagnostics, `$FYAI_TRACE` | `doc/rules/components-and-diagnostics.md` | `doc/source-layout.md`, `doc/context-components.md`, `doc/embedded-images.md` |
| Arena root, branches, refs, merge/rebase, attachments | `doc/rules/store-and-media.md` | `doc/branching.md`, `doc/media.md` |
| Config, schema, catalogue, retries, grammars, OAuth, JSON-RPC | `doc/rules/config-and-providers.md` | `doc/provider-grammars.md`, `doc/canonical-format.md`, `doc/declarative-state.md` |
| Commands, `--output`, completion, model tools, skills | `doc/rules/commands-and-tools.md` | `doc/command-schema-plan.md`, `doc/tools-yaml.md`, `doc/skills.md` |
| Event loop, signals, tool jobs, timeouts, sandbox, sub-agents | `doc/rules/runtime-and-agents.md` | `doc/exchange-scope.md`, `doc/apparmor-userns.md`, `doc/agent-fork-model.md` |
| Sink, rendering, page, work pane, interactive rules | `doc/rules/terminal-ui.md` | `doc/terminal-ui-rules.md` |
| Testing (ASAN, PTY driver, vterm oracles, static builds) | `doc/rules/testing.md` | `doc/pty-driver.md`, `doc/mock-provider.md` |
| Patch review workflow (`master..devel`) | `doc/rules/patch-review.md` | — |

## Build and test

```sh
cmake -S . -B build -G Ninja && ninja -C build
ninja -C build parallel-test          # full test suite
./build/fyai_test --list; ./build/fyai_test oauth/plain_redirect
ctest --test-dir build -R fyai/unit/oauth
cmake -S . -B build-asan -G Ninja -DENABLE_ASAN=ON -DCMAKE_BUILD_TYPE=Debug
```

- Run the full ASAN suite for parser, storage, tool, event-loop, and YAML
  changes.
- Never synchronize tests with `sleep` or fixed delays; wait on observable
  state. Before pushing PTY or timing changes, run
  `ctest --test-dir build -j96 --repeat until-fail:5`.

## C style and documentation

Follow Linux kernel C style: 8-column hard tabs, kernel brace placement, all
declarations at the top of functions (`-Wall -Wextra
-Wdeclaration-after-statement`), `lower_snake_case` identifiers, GNU C2x,
SPDX license headers, and no whitespace-only alignment changes. CMake options
use `UPPER_CASE` with 4-space indentation.

Never put side-effecting calls inside error-check macros; capture the return
value first, then check and `goto` a cleanup label using `fyai_error_check()`
(or the subsystem's wrapper):

```c
	rc = epoll_ctl(el->backend_fd, op, fd, &ee);
	fyai_event_error_check(el, !rc, err_out,
			       "epoll_ctl: %s", strerror(errno));
```

Write comments in concise technical English describing invariants, ownership,
or non-obvious behavior; remove comments that merely restate the code. Follow
ASD-STE100 Simplified Technical English for documentation, comments, and commit
messages.

## Commits

Use an imperative subject with a subsystem prefix (for example, `cli: add
interactive prompt mode`), followed by two or three concise body lines
explaining what changed and why (wrapped at 80 columns), ending with a single
sign-off matching `git config user.name` and `git config user.email`:

```text
Signed-off-by: Name <email>
```

Commit with `git commit -s`. Never sign off as another person; if git
identity is unset, stop and ask. Do not add other attribution trailers. Keep
each commit atomic and buildable in order (implementation, tests, docs), fold
fixes back into the introducing commit, and run `git diff --check` and the
relevant test suites before committing.
