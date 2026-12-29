# Software Design Document: components of fyai as libraries

Status: in progress. Section 11 lists the decisions that are made and those
that are open. Section 12 says what is done. Sections 2 to 9 describe the code
before the work started.

Related documents: `doc/context-components.md` (the components of the
context), `doc/future-cleanups.md` (the split of the TUI from the core),
`doc/command-schema-plan.md`, `doc/agent-transport-isolation-sdd.md`,
`doc/potential-bugs.md` (defects found on the way; section 9.1 to 9.4 say
where each is corrected).

## 1. Goal

Make the reusable components of fyai into libraries of the `libfy*` family,
in the form of libfymd4c, libfypalette, libfytimui and libfyvterm: one public
header set, one symbol prefix, a CMake package, a pkg-config file, its own
tests and its own CI. fyai becomes a consumer of them.

libfyaml is the common dependency of the family, as the `fy` in each name
says. Any library here can use it, generics included.

The front end and the back end of fyai are also split. That split is a
boundary inside fyai, not a library for others (section 8).

Not goals:

- Compatibility with the present internal names. No shims stay.
- A stable ABI before version 1.0 of a library.
- A change of behaviour. Each step moves or cuts, and does not redesign.

## 2. Measurement

The numbers come from `nm` over the objects of a fresh Linux debug build of
`6c7f2ad2`: 245 objects, and for each one the symbols that it takes from the
others. Three limits apply:

- The macOS backends compile to nothing here, so their edges are not seen.
- A dependency on a header alone (a struct field, a macro) is not a symbol.
  Example: `fyai_host_linux.c` includes `fyai_transport.h`.
- A call through a function pointer is not seen.

### 2.1 The present graph is one block

196 of the 245 objects are in one cycle. Each of them reaches all the others,
so today no component above the leaves can be linked alone.

### 2.2 Few edges hold the block together at the bottom

The low layers reach the application through these symbols only:

| From | Symbol | Why it is there |
| ---- | ------ | --------------- |
| `fyai_diag` | `fyai_mkdir_p` | a file helper that is in `fyai_storage.c` |
| `utils` | `fyai_sink_write` | `emit_generic_to_sink()` is display code |
| `utils` | `fyai_ctx_transient_gb` | a helper that takes the context |
| `utils`, `fyai_ws` | base64 functions | they are in `fyai_auth_util.c` |
| `fyai_schema` | `fyai_utf8_length` | one text helper |
| `fyai_redact`, transport | `fyai_secret_clear` | a memory helper that is in `fyai_secret.c` |
| `fyai_remote_tls` | `fyai_cmd_arg_str`, `fyai_remote_mkdirs` | two command handlers and a default path are in the TLS file |

### 2.3 Result of the cuts

The table simulates the cuts of phase 0 (section 9): the helpers above leave
the application, and the mount and namespace functions move to the sandbox.
"Helpers" are the small functions of `utils`, `fyai_buf`, `fyai_host` and
others that a group uses; section 3.3 gives each a home. "Left" is what the
group still takes from the application.

| Group | Lines | Needs | Helpers | Left |
| ----- | ----: | ----- | ------: | ---- |
| event loop | 2894 | diag | 1 | nothing |
| schema validator | 1250 | nothing | 1 | nothing |
| net: sockets, TLS, WebSocket, HTTP server, curl pump | 3520 | diag, event | 9 | the 2 symbols of the TLS file |
| JSON-RPC | 2809 | diag, event, net | 10 | transient builder, `fyai_log_generic` |
| OAuth: JOSE, DPoP, browser flow, discovery URLs, grants | 1051 | diag, event, net | 4 | nothing |
| secret stores | 493 | nothing | 0 | nothing |
| sandbox: Landlock, seccomp, Seatbelt, cover, orphans | 2707 | diag, event | 1 | nothing |
| MCP server side and channel records | 356 | nothing | 2 | nothing |
| file system views, blob store, manifests, capture | 12583 | diag, sandbox | 12 | 2 tmpfs helpers |
| credential broker (transport) | 4228 | diag, event, net | 13 | redaction, log, transient builder, the Claude and Codex programs |

This does not say that the work is only to move files. Many of these functions
take `struct fyai_ctx *`. Most use it for two things: the loop and the
diagnostics (`fyai_httpd.c`, `fyai_net.c` and `fyai_ws_client.c` read no other
state from it). Section 4 replaces that argument.

Three components are not ready, whatever is moved:

- The command engine. `fyai_cmd.c` holds the table of all handlers, and
  `fyai_cmd_complete.c` reads the catalogue, skills, branches and configuration.
- The MCP client. `fyai_mcp.c` has 9204 lines and mixes the protocol with
  skills, questions, media, the decider and the confinement of tools.
- The front end and the back end (section 8).

## 3. The libraries

The names and prefixes are proposals. The prefixes in use are `fypal`, `fymd`,
`fytim`, `fyvt`, `fymm` and `fyts`.

libfyaml is common to all, except `libfybuf`, which needs only libc. The last
column gives the others. `libfyutil` is below all but `libfydiag` and
`libfybuf`, and is named only where nothing else brings it.

| Library | Prefix | Content | Depends on |
| ------- | ------ | ------- | ---------- |
| `libfyutil` | `fyut_` | small helpers: JSON strings, UTF-8, base64, hex, paths | |
| `libfydiag` | `fydg_` | collected diagnostics, trace records, transfer between processes | |
| `libfybuf` | `fybuf_` | contiguous byte buffer, and a byte queue | |
| `libfyev` | `fyev_` | event loop, timers, deferred work, signals, children, loop dump | diag |
| `libfyschema` | `fysc_` | JSON Schema validator | util |
| `libfydiff` | `fydf_` | unified line diff, diff statistics, patch application | util, buf, diag |
| `libfycmd` | `fycmd_` | commands from a schema: parser, slash lines, completion, help, manual page | schema, buf, diag |
| `libfynet` | `fynet_` | sockets, TLS, WebSocket codec and client, HTTP server, curl pump | event, buf, diag, OpenSSL, libcurl |
| `libfyrpc` | `fyrpc_` | JSON-RPC 2.0 over stdio, socket, HTTP and tunnel | net, event, buf, diag |
| `libfyauth` | `fyauth_` | JOSE, DPoP, the OAuth browser flow, discovery, grants, secret stores | net, event, buf, diag, OpenSSL |
| `libfymcp` | `fymcp_` | MCP protocol, server and client | rpc, auth, schema, buf, diag |
| `libfysandbox` | `fysb_` | confinement, namespaces and mounts, covers, orphans | event, diag |
| `libfybroker` | `fybrk_` | credential transport: frames, admission, grants, client, server | net, event, buf, diag |
| `libfyview` | `fyview_` | blob store, manifests, project capture, ignore rules, overlay views | sandbox, diag |

```
 application:   fyai (engine, front end, policy, data)
                  |
         +--------+--------+---------+
        mcp      cmd     broker    view
       / | \      |        |         |
    rpc auth schema        |      sandbox
      \  |                 |         |
       net ----------------+         |
        |                            |
       event ------------------------+
        |
       diag         (also used by cmd, view and mcp)
        |
      util          (used by all but diag and buf)
        |
     libfyaml       (used by all but buf)

       buf          (used by net, rpc, auth, broker, cmd and mcp; needs libc)
```

### 3.1 Your list and this list

| You named | Here | Note |
| --------- | ---- | ---- |
| event loop, deferred and timer execution | `libfyev` | The named waits (`fyai_waitq`, `fyai_wait`) stay in fyai: they know agents, monitors and questions. |
| web server | `libfynet` | With the WebSocket and TLS code that it already uses. |
| JSON schema | `libfyschema` | The best pilot (section 9). |
| command line parser and slash commands | `libfycmd` | Needs an interface first (section 5.3). |
| JSON-RPC | `libfyrpc` | |
| JSON-RPC based JWT | `libfyauth` | The JWT code does not use JSON-RPC. It signs OAuth assertions and DPoP proofs, and only the MCP and OAuth code calls it. It thus belongs with OAuth. |
| MCP | `libfymcp` | The server first, the client later. |
| sandboxing | `libfysandbox` | |
| transport isolation | `libfybroker` | |
| front matter and back end | inside fyai | Section 8. |

### 3.2 Others that qualify

These have value for others, but no library above needs them. Do them after the
list above, and only when a second user exists.

| Candidate | State |
| --------- | ----- |
| Diff and patch (`fyai_diff`, `fyai_patch`) | Takes only diagnostics and small helpers. Easy. |
| PTY driver, screen oracle and cast recording | A test tool for terminal programs. The siblings can use it for their tests. The recorder and driver are separable; the terminal session is not. |
| Kitty graphics (`fyai_gfx`) | Small. It fits better in libfytimui than alone. |
| Prebuilt generic images (`fyai_mkimage`) | libfypalette has its own copy of the idea (`fypal-mkimage`). Move one tool to libfyaml. |
| Provider grammars and streams | A model client library is attractive, but `fyai_stream.c` draws bands and Markdown. It needs the front end split first. |
| Provider and model catalogue | Mostly data and policy of fyai. Leave it. |
| Arena, branches and merge | The core of fyai: 490 reads of the context. Leave it. |

### 3.3 Helpers: libfyutil and libfybuf

`libfyutil` holds the small helpers that more than one library needs. It is
also the place where a helper waits for libfyaml: libfyaml takes no new
interface before its 1.0 release, and some of these belong there after it.

| Helper | Used by | Home | To libfyaml after 1.0 |
| ------ | ------- | ---- | --------------------- |
| JSON string parse and emit | RPC, auth, broker, MCP | `libfyutil` | yes, they are thin wrappers of its generic operations |
| UTF-8 scan and length | schema, front end | `libfyutil` | candidate |
| base64, hex | net, auth, views, front end | `libfyutil` | candidate |
| `path_beneath`, `mkdir_p`, random bytes, memory clear, memfd | several | `libfyutil` | no |
| process group kill, child list, pidfd | event, sandbox, broker | `libfyev`, with its child sources | no |
| scratch memory, `fyai_wire` | views | `libfyview`, private | no |
| cgroup and namespace checks, channel setup | broker | `libfybroker`, private | no |
| opening a browser | auth | an operation of the caller | no |

Rules for `libfyutil`, so that it does not collect everything:

- A helper enters when two libraries need it. One user means a private copy.
- It has no process state, no policy and no diagnostics: a function returns an
  error and the caller reports it.
- When a helper goes to libfyaml, the users change to the new name in one series
  and the old function is deleted. No alias stays.

`libfybuf` is a library of its own. The buffer has no tie to the event loop: the
loop does not use it, and it includes only libc headers. 88 other files in 12
directories of fyai use it, mostly to build text. libfymd4c and libfymermaid
each have a private buffer of the same kind and can take this one later.

**Room for a segmented buffer.** The present code is good enough for the first
version. Later it can become a chain of segments, as `sk_buff` or `mbuf`, so the
interface must not prevent that. Today it does: a build with the fields marked
as deprecated gives about 1500 direct uses of `data`, `len` and `off`, in 84
files. Most of these build text and need one block that ends in a NUL. Only 9
files take bytes from the front with `fyai_buf_consume()`, and those are the
I/O paths that a chain helps.

So the library has two types from the start:

- `struct fybuf`: contiguous text or bytes. Public fields, valid when zeroed,
  as today. It stays contiguous.
- `struct fybuf_queue`: append at the end, read from the front. Its fields are
  private by contract, and access is by calls only, such as `append`, `peek`
  (the first contiguous part), `iovec`, `pullup` and `consume`. The first
  version is the present code behind these calls. A chain can replace it with
  no change of a caller.

The `off` field and `consume` leave `struct fybuf`. The present queue gives the
space at its front back only when it becomes empty, so a queue that always holds
some bytes keeps growing (`doc/potential-bugs.md`, entry 1). Patch B0
corrects this before the queue type is made.

## 4. Rules for every library

1. **No context.** No public or private header names `fyai_ctx`, `fyai_cfg` or
   `fyai_app`. A constructor takes a configuration struct with the
   dependencies that it needs.
2. **Mechanism, not policy.** This is the rule of libfypalette. A library has no
   name of a provider, a path under `.fyai`, a tool name or a default that a
   user can see. The caller states them.
3. **Errors go to the sink that the caller gives** (section 4.1).
4. **Memory is owned by the object.** No library has a "transient builder" of
   its host. An object owns a builder, or the caller gives one for the call.
5. **No environment variables.** `FYAI_EVENT_NO_POOL`, `FYAI_REMOTE_NO_IMAGE`,
   `FYAI_TRACE` and the cover variables are read in low files today. Each
   becomes an option, and fyai reads the variable. The cover variables carry
   state into a child program, so the caller gives their prefix.
6. **Process-wide state is explicit.** Signal handlers, the child reaper, the
   crash handler and `curl_global_init()` have one owner in a process. The
   owner is chosen by a call of the application.
7. **Fork is part of the interface.** Each object with descriptors, sources or
   children has an `abandon()` call for a forked child, as the components have
   today. A library documents what is safe between fork and exec.
8. **Capability, not platform.** The `_linux`, `_macos` and `_none` backends
   move with their component.
9. **Booleans are `_Bool`.** fyai forces `fyai_bool.h` into each file, because
   libfyaml encodes an `int` as an integer. Each library that builds generics
   needs the same flag, and a test that a flag is encoded as a boolean.

### 4.1 Errors: libfydiag

The diagnostics are the widest dependency, so this library is first. The rule
that the first error is the cause must hold across all the libraries of one
operation, so they must raise into the same sink. An interface alone, with a
collector in each program, would leave that rule to each caller.

`libfydiag` is `fyai_diag` made general. It keeps the sink with its builder,
the lock-free append, the demotion of later errors, the drain and its taps,
the trace file, and the transfer to another process with
`fyai_diag_take_generic()` and `fyai_diag_adopt()`.

What changes:

- `enum fyai_error_module` is a list of the subsystems of fyai. It becomes a
  string, so a library states its own domain ("event", "http"). The check that a
  file must name its module stays: the macros read `FYDG_DOMAIN`. 58 files of
  fyai name `FYAIEM_UNKNOWN` today, and can then get a true name.
- `struct fyai_diag` becomes opaque.
- `fyai_ctx_diag()`, `fyai_cfg_diag()` and the `fyai_error()` macros stay in
  fyai, as thin wrappers. So the call sites of fyai do not change.
- `FYAI_TRACE`, `FYAI_TRACE_LEVEL` and `~/.fyai/trace.log` become options that
  fyai sets.
- The trace descriptor, its tag, the taps, the bare flag and the highest
  drained severity are process-wide. The trace stays so. The bare flag, the
  severity and the tap of the drain move into the sink (patch D2).
- `fyai_diag_adopt_agent()` is policy of the sub-agents and becomes a filter of
  `adopt`.
- `parse_diag_text()` and the core of `parse_diag_report()` come in, as the
  bridge from a parse error of libfyaml. A wrapper that takes the context stays
  in fyai.

It is not the `struct fy_diag` of libfyaml. That one is public too, but its
modules are a fixed list of the stages of the parser, and its records carry
tokens and positions of a document. The names are one underscore apart
(`fy_diag` and `fydiag`), so the prefix is `fydg_`.

A NULL sink reports warnings and errors at once to standard error, as now. The
existing siblings do not have to change; they can take the library later.

**One copy in a process.** libfymd4c takes libfyts in as a static archive with
hidden symbols. `libfydiag` and `libfyev` must not be taken in that way: they
hold process state, and two copies would give two traces and two owners of the
signals. A shared library links to them as shared.

### 4.2 Example

```c
struct fyhttpd_cfg {
	struct fyev_loop *loop;
	struct fydg *diag;
	size_t max_conns, max_body;
	/* as struct fyai_httpd_opts */
};
```

`fyai_httpd_new(ctx, opts, ops)` is already near this form. `loop` is an option
that defaults to the loop of the context. It becomes required.

## 5. The components with special work

### 5.1 Event loop

- `fyai_ctx_loop()` and `fyai_ctx_loop_abandon()` leave the file. The second
  clears `ctx->link->curl_state`, which belongs to the curl pump.
- `struct fyai_loop` is public today with all its fields. It becomes opaque.
- Allow many loops, with one owner of the signals.
- `on_interrupt`, the SIGINT watchdog and `terminate_pending` are the policy of
  an interactive program. Put them in a separate header of the library, so
  that a server does not take them.

### 5.2 Net and JSON-RPC

- Split `struct fyai_link`. The multi handle, the loop and the sink become the
  curl pump in `libfynet`. The credential, headers, request cache and Claude
  CLI stay in fyai as the model connection. JSON-RPC takes from the link only
  the pump and the user agent.
- `fynet_append_header()`, `fynet_make_header()` and `fynet_write_response()` go from `utils` to
  `libfynet`. No other helper needs libcurl.
- `libfynet` has a build option that omits libcurl, for a user that wants only
  the server. `fyai_net_url_parse()` uses the URL API of libcurl, so it goes
  with the option.
- Results and error data are values in the transient builder of the context.
  They must live in a builder of the request, until
  `fyrpc_request_destroy()`. This changes a lifetime: 14 places read them
  (patch P0.8).
- `fyai_log_generic()` goes behind the sink: a connection hands a record of
  each request to its diagnostics object, and the application installs the
  writer there one time.
- `fyai_wire.c` is not part of JSON-RPC. Only the Linux views use it, so it
  goes to `libfyview`.

### 5.3 Commands

The parser, the split of a slash line, the binding of options, the completion
of names and the help are general. The library gets a registry object in place
of the embedded one:

```c
struct fycmd_cfg {
	fy_generic definitions;		/* the parsed commands document */
	fycmd_fn (*handler)(void *user, const char *name);
	const struct fycmd_kind *kinds;	/* completion providers of the caller */
	const struct fycmd_present_ops *present;
	struct fydg *diag;
	void *user;
};
```

- The handler table, the embedded YAML, the skills in the help and every
  completion kind that reads data stay in fyai.
- `struct fyai_cmd_call` loses `ctx` and gets the `user` pointer.
- The presentation of a result (`fyai_result()`, panes, pages) is a set of
  calls. The library gives the generic and the wanted format.
- The keywords of the parser and of completion are `x-fy-*`, such as
  `x-fy-positional`. The meta schema `command.schema.yaml` goes with them.
  `x-fyai-model` and `x-fyai-scope` belong to the configuration and stay.
- The help pages and the reference stay in fyai.

### 5.4 Sandbox and views

The sandbox and the views need each other today:

- `fyai_sandbox_linux.c` and `fyai_cover_linux.c` call `fyai_fsview_hide()`,
  `_drop_capabilities()`, `_hide_usable()`, `_holder()`, `_mounts()`, `_outer()`
  and `_tmpfs_ready()`.
- `fyai_fsview_linux.c` calls `fyai_sandbox_apply()`.

The first group is about namespaces and mounts, not views. It moves down into
`libfysandbox`, and the views stand on the sandbox. The views also
resolve the tmpfs list from the configuration. The caller does that in place of
them, and the tmpfs helpers stay in fyai with the profiles (patch P0.9).

- `fyai_sandbox_spec` is already free of the context and is the public
  interface. `fyai_env_sanitize_policy()` takes the context and stays in fyai.
- The profile and layer resolver (`fyai_sandbox_profile.c`) stays at first. It
  takes generics and can follow, with the profiles still as data of fyai.
- `fyai_shell_sandbox.c` and `fyai_home.c` are policy and stay.
- The seccomp filter is generated by a host program, and a cross build has
  none. `fyai_sandbox_udp_deniable()` already tells a caller. Commit the
  generated filter for each architecture, so that a cross build has it too.
- This is a security boundary. The report of what was enforced is part of the
  result of `apply`, so a caller can fail closed. Tests of denial run in the CI
  of the library on a kernel with Landlock, and must fail there, not skip.

### 5.5 Credential broker

- `fyai_transport.c`, `_msg.c`, `_ctl.c`, `_client.c` and `_server.c` go to the
  library. `_boot.c`, `_cfg.c` and `_verb.c` stay: they are start-up,
  configuration and a command.
- The server calls the Claude and Codex programs by name. Replace this with a
  registered backend for a program profile.
- `enum fyai_access_policy` names the session headers of some providers. The
  profile carries the header as data in place of it.
- Redaction (`fyai_redact`) goes with the broker, because it is needed at the
  point where the secret is known.
- The wire format has a version. A client and a server of different library
  versions must refuse each other in a clear way.

### 5.6 MCP

- The server side (`fyai_mcp_server`) has no ties and can be first.
- Divide `fyai_mcp.c` inside fyai before a move: connection and revisions,
  authorization, catalogue of tools, and the host part. The host part is what
  calls skills, questions, media, the decider, `fyai_tools_confine()`, the event
  core and the UI model.
- The library calls the host through operations: `spawn`, `elicit`, `sample`,
  `roots`, `token_load`, `token_store`, `open_url`, `event`.
- The conformance suite in `tests/conformance` moves with it.

### 5.7 Auth

- `fyai_auth_util.c` holds three things. The base64 codecs go to `libfyutil`,
  `fyai_auth_verify_id_token()` goes to `libfyauth`, and the state files and
  the ChatGPT request adapter stay in fyai.
- `fyai_mcp_oauth.c` uses the context and `fyai_cred`. It goes with the MCP
  client, not with the first version of `libfyauth`.
- The secret stores need the name of the service from the caller.
- `fyai_cred.c` and the subscriptions are policy and stay.

## 6. Form of a library

As libfypalette, which is the newest and simplest:

- `include/libfyX.h`, or that and `include/libfyX/*.h` for a large one, with
  `FYX_EXPORT`, `extern "C"` and version macros that CMake checks.
- `-fvisibility=hidden`, and the targets `libfyX::libfyX` and
  `libfyX::libfyX_static`.
- `libfyX-config.cmake`, `libfyX.pc`, `BUILD_FYX_TESTS`, `ENABLE_ASAN`.
- `README.md`, `CLAUDE.md`, a reference in `doc/`, an example program, MIT
  license.
- CI: gcc and clang, shared and static, ASAN, macOS. Add musl, since fyai has a
  musl static build.

`cmake/FyDeps.cmake` resolves them with one line each. Two weak points become
serious with thirteen more libraries that change often:

1. **An installed library wins over the pin.** `find_package(${name} QUIET)`
   asks for no version, so an old installed copy is used without a message.
   Give `fyai_fy_dep()` a minimum version and pass it on (patch W5).
2. **All 0.x versions share one SONAME.** libfypalette, libfytimui and
   libfyvterm use the major version as SOVERSION, so each 0.x is `.so.0`, and
   `SameMajorVersion` accepts each. Until 1.0, use `0.MINOR` as SOVERSION and
   `SameMinorVersion`. Raise the minor version at each break
   (patch W6 for the present siblings).

A library never fetches a sibling. It uses the target of its parent, then a
package, and else stops with an error. Only the top project has pins, so a
build has one copy of each library. libfymd4c breaks this rule for libfyts
(section 7.2).

## 7. Where the code lives

### 7.1 Inside first, then out

Decided. Each library starts as a full project in `lib/libfyX/` of the fyai
repository, with the layout of section 6, that also builds alone. fyai uses it
with `add_subdirectory()`. The interface settles there with atomic commits.
Then the library moves to its own repository, with its history, by
`git filter-repo` or `git subtree split`. One line of `fyai_fy_dep()` and one
submodule of the wrapper replace the directory.

A library moves out when:

- it builds and passes its tests alone, on each platform of its CI;
- its public header did not break during a number of weeks of normal fyai work;
- its reference and example exist; and
- there is a second user, or a plan for one.

The scale of the calls shows why this matters. 89 files include `fyai_event.h`,
with about 1490 uses of `fyai_event_` functions; there are about 960 of
`jsonrpc_` and 860 of `fyai_buf_`. Rename with a script, in one commit for each
library that changes nothing else, when the library enters `lib/`.

### 7.2 The wrapper project

`fyaiwrapper` is a repository that holds fyai and each `libfy*` library as git
submodules, and builds them as one CMake project:

```
fyaiwrapper/
  CMakeLists.txt        adds each library in dependency order, then fyai
  CMakePresets.json     debug, asan, release, static, musl
  .gitmodules           relative URLs: ../libfyaml.git
  libs/libfyaml  libs/libfypalette  libs/libfyts  libs/libfymd4c
  libs/libfymermaid  libs/libfytimui  libs/libfyvterm
  libs/libfydiag ...    each library when it leaves lib/ of fyai
  fyai/
  scripts/              pin check, release archive
```

What it gives:

- One clone and one build, with no installed `libfy*` and no fetch of them.
- One commit names a set of revisions that work together. A change over three
  libraries is one wrapper commit, and `git bisect` works over the wrapper.
- One flag for all. `ENABLE_ASAN=ON` reaches each project.
- One place for the CI that tests the tips of all libraries together.

It holds no code of its own. fyai still builds alone with its pins, and each
library still builds alone.

**Trial.** A prototype was made with clones at the pins of `6c7f2ad2`, and then
deleted. It works with the present code, since `fyai_fy_dep()` already takes a
target of its parent:

| Mode | Result |
| ---- | ------ |
| Shared | Builds. The binary links only to the submodule libraries, and no compile or link command names `/usr/local`, though the libraries are installed there. |
| ASAN | Configures, and each of the projects has the sanitizer flags. Not built. |
| `FYAI_MOSTLY_STATIC` | Fails, and builds after the first change below. |
| Tests | All 848 unit tests of fyai pass. The other 783 tests were not run. |

It needs these changes:

1. **fyai**: its libfyaml block does not look for a target of the parent. In a
   static build it then defines `libfyaml::libfyaml` a second time and stops. Two
   guards correct it (patch W1).
2. **libfymd4c**: in `auto` mode it looks for an installed libfyts before a
   target of the parent, and stops when both exist. The trial used
   `MD4C_FYTS_PROVIDER=fetch` with `FETCHCONTENT_SOURCE_DIR_LIBFYTS` set to the
   submodule. The correct change is to take the target first (patch W2).
3. **Options**: the wrapper turns off the tests and tools of the libraries by
   default, and has one option that turns them on.
4. **Offline builds**: libfyts still fetches tree-sitter, and a static fyai
   fetches curl. Add both as submodules and give them with
   `FETCHCONTENT_SOURCE_DIR_*`.

Rules:

- **Two sets of pins.** The pins are now in five files of fyai, which
  `scripts/update-pins.py` edits. The submodules are one more. During
  development the wrapper can be ahead. At a release of fyai both must be equal,
  and a script of the wrapper checks it in the CI.
- **Release archive.** The source archives that GitHub makes do not hold
  submodules. The wrapper makes its own.
- **Order of a change over projects**: commit in the libraries, then in fyai
  with the new pins, then in the wrapper.

The wrapper does not wait for the split. It is useful now for the seven
libraries that exist.

## 8. Front end and back end

This is the largest task and the least like a library.

- 61 files outside the display call it: 354 symbols in 33 files.
- The display calls the rest: 322 symbols in 59 files. About a fifth of these
  are helper, event and diagnostic functions, which are permitted.

(Display is `src/front/`, `fyai_remote_ui.c` and `fyai_render.c`.)

The process split of `doc/future-cleanups.md` is already the only interactive
architecture: the client has the terminal, the worker has the arena, and
frames connect them. The code has not followed the processes. Both sides are
linked from one block and can call each other, though at run time they are in
different processes.

Target, as static libraries inside the repository:

```
 fyai-ui      renderer, page, work pane, prompt, browser, remote client
    |
 fyai-proto   UI model stores, frames, queries, requests, output operations
    |
 fyai-engine  context, arena, tools, providers, agents, worker
```

`fyai-ui` and `fyai-engine` both use `fyai-proto` and do not link to each other.
Only `main.c` and the command handlers link to both. A front end in another
language then needs only the documented protocol.

Order:

1. **Freeze.** A test compares the edges of the objects with a list in the
   repository. A new edge fails. The list can only get shorter.
2. **Output.** 32 back end files use the sink. Divide `fyai_sink` into the
   operations (`fyai_out`, in `fyai-proto`) and the renderer. The frame sink
   shows that the operations can cross a process.
3. **Terminal mechanism that is not display.** `fyai_terminal_session`, the PTY
   and the screen model are used by the tools. They are engine or library code
   in the wrong directory.
4. **The large callers,** by number of symbols: `fyai_shell_session` (65),
   `fyai.c` (62), `fyai_agents` (43), `fyai_tools` (37), `fyai_tool_job` and
   `fyai_claude_sdk` (31 each), `fyai_stream` (29). Each call becomes a store
   write, a request, or is deleted because the worker has no display.
5. **The display's reads** of branches, configuration, media and agents become
   queries, as `fyai_query` does now.
6. **Display configuration,** step 5 of the plan in `doc/future-cleanups.md`.

It does not depend on the libraries, and can run beside them from P0.1 on.

## 9. Detailed plan

Each patch builds, passes the full suite, and is one commit or a short series.
The numbers of files and calls are from `6c7f2ad2`.

### 9.0 Order

| Track | Content | Can start | Blocks |
| ----- | ------- | --------- | ------ |
| W | wrapper and CMake | now | phase 5 only |
| 0 | cut the edges | now | phases 1 to 4 |
| 1 | diag, util, buf, schema | diag: P0.2 and P0.5; util: P0.2 and P0.3; buf: now; schema: util | 2, 3, 4 |
| 2 | event, net, RPC | after phase 1, with P0.4 to P0.8 | auth, broker, MCP |
| 3 | sandbox, auth, cmd, MCP server | see 9.5 | 4 |
| 4 | broker, MCP client, view | see 9.6 | |
| F | front end and back end (section 8) | after P0.1 | |

Track W and phase 0 do not touch the same files, except `CMakeLists.txt`.

### 9.1 Track W: the wrapper

| Patch | Project | Change | Check |
| ----- | ------- | ------ | ----- |
| W1 | fyai | `cmake: take libfyaml from the parent project` | static build in the wrapper |
| W2 | libfymd4c | `cmake: take libfyts from the parent project` | build in the wrapper with libfyts installed |
| W3 | fyaiwrapper | first commit: seven submodules, fyai, presets | shared, ASAN and mostly-static builds; full suite |
| W4 | fyaiwrapper | CI, and the script that compares the pins | a wrong pin fails |
| W5 | fyai | `cmake: ask for a minimum version of a libfy library` | an old installed copy is refused |
| W6 | libfypalette, libfytimui, libfyvterm | `cmake: use the minor version in the SONAME before 1.0` | two 0.x versions installed side by side |

**W1.** Both guards are needed. With the first one alone, the shared build
goes on to fetch libfyaml:

```cmake
# Find libfyaml
if(TARGET libfyaml::libfyaml)
    # given by the parent project
elseif(FYAI_STATIC_DEPS)
    ...
if(NOT FYAI_STATIC_DEPS AND NOT libfyaml_FOUND AND NOT TARGET libfyaml::libfyaml)
```

**W2.** In `auto` mode, test for the target of libfyts before
`find_package(libfyts)`. Then the wrapper needs no `MD4C_FYTS_PROVIDER=fetch`.
fyai must take the new pin of libfymd4c.

**W3.** The top `CMakeLists.txt` does these steps in this order:

1. Set `CMAKE_POLICY_DEFAULT_CMP0077` to `NEW`, so that a plain variable of the
   wrapper sets an option of a project.
2. Turn off the programs, tests and tools of the libraries. One option,
   `FYWRAPPER_LIB_TESTS`, turns them on.
3. Turn `BUILD_TESTING` off, add libfyaml, libfypalette, libfyts, libfymd4c,
   libfymermaid, libfytimui and libfyvterm, and turn it on again.
4. Add fyai.

The first commit uses the pins that fyai has at that time, and for libfyts the
pin that libfymd4c has. tree-sitter and
curl become submodules in a second commit, and a CI job without network access
then proves the offline build.

**W4.** The CI matrix is that of fyai, plus a weekly job that builds the tips of
all the submodules. That job reports a break and does not stop a merge.

**Defects.** W1, W2, W5 and W6 correct the entries 6, 5, 3 and 4 of
`doc/potential-bugs.md`. W6 changes the name of a library file, so fyai takes
the new pins at the same time.

### 9.2 Phase 0: cut the edges

No library yet. Each patch is useful alone. P0.6 to P0.9 change code, so they
can change behaviour. The others only move it. P0.10 is a move too, but of a
security boundary.

| Patch | Subject | Needs |
| ----- | ------- | ----- |
| P0.1 | `tests: guard the edges between component groups` | |
| P0.2 | `core: move the small helpers out of the application` | P0.1 |
| P0.3 | `core: divide utils.c` | P0.2 |
| P0.4 | `remote: move the commands out of the TLS file` | P0.2 |
| P0.5 | `core: move the context accessors to the application` | P0.1 |
| P0.6 | `net: make the curl pump an object` | P0.5 |
| P0.7 | `jsonrpc: take the user agent and a log tap from the owner` | P0.6 |
| P0.8 | `jsonrpc: own the builders` | P0.7 |
| P0.9 | `fsview: take the tmpfs list from the caller` | P0.1 |
| P0.10 | `sandbox: own the namespace and mount functions` | P0.9 |
| P0.11 | `build: remove unused includes of the application` | all |

**P0.1, the edge test.** A script, `tests/lib-edges.py`, runs `nm` over the
objects of the `fyai` target and compares two things:

- `tests/lib-groups.txt` gives the group of each source file and the groups
  that each group may use, as in the table of section 3.
- `tests/lib-edges-allow.txt` holds each edge that breaks this today.

A new edge fails, and so does a line of the list that is no longer true, so the
list can only get shorter. A source file without a group fails too. This is the
model of `tests/sink-only.sh`. It needs a list for Linux and one for macOS.

A second check covers what `nm` does not see: a list of the low files that
include `fyai.h`. There are 21 today: 5 of the sandbox, 5 of the net and
JSON-RPC, 3 of the views, 2 each of the event loop and the broker, and one each
of the diagnostics, the schema, OAuth and the TLS file.

**P0.2, the helpers.** Each function goes to a file that will become a file of
its library. The names stay until the library is made.

| Function | From | To | Files that use it |
| -------- | ---- | -- | ----------------: |
| `fyai_mkdir_p()` | `fyai_storage.c` | `core/fyai_path.c` | 6 |
| base64 encode, decode, and the URL forms | `fyai_auth_util.c` | `core/fyai_base64.c` | 12, 8, 6, 4 |
| `fyai_secret_clear()`, `_clear_and_free()` | `fyai_secret.c` | `core/fyai_mem.c` | 9, 12 |
| `fynet_append_header()`, `fynet_make_header()`, `fynet_write_response()` | `utils.c` | `net/fyai_httputil.c` | 8, 4, 3 |
| `emit_generic_to_sink()`, `_anchored()` | `utils.c` | `front/fyai_sink.c` | 4, 2 |
| `parse_diag_text()`, `parse_diag_report()` | `utils.c` | `core/fyai_diag.c` | 5 |

`parse_diag_report()` takes the context. Its core takes a sink, and a wrapper
of the old name stays in fyai.

**P0.3, utils.c.** It has 71 functions. It becomes:

| File | Content | Later home |
| ---- | ------- | ---------- |
| `fyai_utf8.c` | UTF-8 scan and length | `libfyutil` |
| `fyai_json.c` | JSON strings: parse and emit | `libfyutil` |
| `fyai_hex.c` | hex decode and dump | `libfyutil` |
| `fyai_path.c` | `path_beneath`, `mkdir_p`, private directories, file read and write | `libfyutil`, in part |
| `fyai_proc.c` | group kill, close of descriptors, self exec, stack | `libfyev`, in part |
| `fyai_text.c` | ANSI, width, display text | the front end |
| `utils.c` | what is left | fyai |

`utils.h` includes the new headers at first, so no caller changes. A last
commit of the series removes that and gives each file its true includes.

**P0.4, the TLS file.** `fyai_cmd_remote_fingerprint()` and
`fyai_cmd_remote_rekey()` go to a new `remote/fyai_remote_key.c`, together with
`fyai_tls_default_path()`. The TLS functions then take the path from the
caller. This cuts the last two symbols of the net group.

**P0.5, the accessors.** `fyai_ctx_loop()` (68 files), `fyai_ctx_loop_abandon()`
(5), `fyai_ctx_diag()` (32) and `fyai_cfg_diag()` (8) go to `core/fyai_app.c`
with their declarations. No caller changes.

**P0.6, the curl pump.** `fyai_curl_state_get()`, `fyai_curl_submit()` and
`fyai_curl_cleanup()` use only three fields of `struct fyai_link`: `loop`,
`diag` and `curl_state`. They become an object:

```c
struct fyai_curl_pump *fyai_curl_pump_create(struct fyai_loop *loop,
					     struct fyai_diag *diag);
void fyai_curl_pump_abandon(struct fyai_curl_pump *pump);
void fyai_curl_pump_destroy(struct fyai_curl_pump *pump);
struct fyai_curl_transfer *
fyai_curl_submit(struct fyai_curl_pump *pump, CURL *easy,
		 fyai_curl_complete_fn complete, void *userdata);
```

- `struct fyai_app` owns the pump, before the link. The link borrows it.
- 16 calls in 9 files, and 5 in `tests/fyai_curl_test.c`, change their first
  argument.
- `fyai_app_test.c` reads `curl_state` and needs a call in its place.
- A forked child abandons the pump. Keep the order: pump before loop.

The other fields of the link stay as they are. They are the model connection.

**P0.7, JSON-RPC.** `fyrpc_conn_http()` takes the pump, and the user agent
is a hook of the owner. The calls of `fyai_log_generic()` become
`fyai_diag_record()` on the sink that `jsonrpc_conn_set_diag()` gives the
connection. The writer is on the sink (`fyai_diag_set_record_tap()`), so other
components can use it with no tap of their own.

**P0.8, the builders.** 12 places use the transient builder of the context.
This is the patch with the most risk of phase 0.

| Kind | Places | New owner |
| ---- | ------ | --------- |
| Encode a frame that is sent at once | reply, method not found, stdio submit, HTTP send and submit, tunnel submit, cancel | a scratch builder of the connection, reset when the frame is encoded |
| A result or an error that a caller reads later | line parse, SSE parse, HTTP result (2), error data | a builder of the request, which lives until `fyrpc_request_destroy()` |

The danger is a reader that keeps the value after it destroys the request. It
is correct today, since the transient builder lives to the end of the turn.
Check each of these, and copy the value where it is kept:

- `fyai_mcp.c` (seven places, two of them error data)
- `fyai_agents.c` (three), `fyai_tools.c` (two)
- `fyai_agent.c` and `fyai_tool_job.c` (one each)

Do it in two commits: first a test that destroys the request and then reads
what the caller kept, under ASAN, and then the change. A reset of the scratch
builder is not enough for ASAN to see a stale read; the test must destroy it.

**P0.9, the tmpfs list.** `fyai_fsview_linux.c` resolves the tmpfs paths from
the configuration when it enters a view. That is policy. The caller resolves
the list with `fyai_sandbox_tmpfs_paths()` and passes it. `fyai_home.c` and
`fyai_shell_sandbox.c` already do this for their own use.

**P0.10, the namespace functions.** A new `sandbox/fyai_ns_linux.c`, with
`_macos` and `_none` files, takes 24 functions (572 lines) from
`fyai_fsview_linux.c`. 29 functions (1151 lines) stay. The division is clean:

- The part that moves calls nothing that stays, and one helper outside:
  `fyai_mkdir_p()`.
- The part that stays calls four that move: `view_namespace()`,
  `view_clone_init()`, `view_drop_capabilities()` and `view_mount_tmpfs()`.
  These get names of the sandbox, `fyai_ns_*`, and a private header.
- `view_parent_exit` and its two companions, and `view_holder_grace_ms`, move.
- The dispatch in `fyai_fsview.c` for hide, holder, mounts, outer, tmpfs, parent
  exit and grace moves.

Code of a security boundary moves here. Make it a pure move, reviewed with
`git diff --color-moved`, and rename in a second commit.

**P0.11, the includes.** `fyai_schema.c` includes `fyai_sink.h`, and
`fyai_host_linux.c` includes `fyai_transport.h`; neither seems to use it. The
21 low files change `fyai.h` for what they need, where the patches above made
this possible.

**Phase 0 ends when** the allow lists have no line for the groups event, schema,
net, RPC, OAuth, secrets, sandbox and MCP server. The view group may keep none,
and the broker keeps what section 2.3 gives it.

### 9.3 Phase 1: the foundation

**Common steps.** Each library enters `lib/` by the same series:

1. `NAME: remove the ties to fyai`, in place, with the old names.
2. `lib: add libfyX`: the project frame of section 6, with no code of fyai.
3. `lib: move NAME to libfyX`: `git mv`, and the rename by script. Nothing else,
   so that the history and the review stay readable.
4. `libfyX: add tests, reference and example`. Its unit tests leave `fyai_test`.
   `fyai_test.h` and `fyai_test_registry.h` do not depend on fyai, so each
   library takes a copy.
5. `ci: build libfyX alone`: the checks of section 10.

`fyai_test` compiles all the sources of fyai itself. It links to the library
from step 3, so internal functions of a library are tested in the library.

**1a. libfydiag.** It is first, because all that report an error stand on it. It
does not need `libfyutil`.

| Patch | Change | Affected |
| ----- | ------ | -------- |
| D1 | The application holds a pointer to the sink. Accessors replace the fields. | `fyai_app.h`, and `fyai_diag_test.c`, which reads `fp`, `mask` and `source` |
| D2 | The bare flag, the drained severity and the tap of the drain go into the sink. | `fyai_ui.c`, `fyai_uilog.c` |
| D3 | The module becomes a domain string. | below |
| D4 | The trace is configured by the caller. | `main.c`, `fyai_diag.c` |
| D5 | `adopt` takes a filter; `adopt_agent` becomes one in fyai. | `fyai_tool_job.c` |
| D6 | The common steps 2 to 5. | |

**D2** seems safe now. The comment says that a configuration change replaces the
sink, but `fyai_diag_setup()` has one caller, the application, and the sink
lives as long as the process. Test it with a configuration change in `/config`.

**D3** needs no change of a call site. The names stay as strings:

```c
#define FYAIEM_UNKNOWN	NULL
#define FYAIEM_CONFIG	"config"
```

so `#define FYAI_MODULE FYAIEM_CONFIG` still compiles in all the files that
raise. The `module` field of a record changes from a number to a string. Records
cross from the worker to the client, so a client and a worker of two versions
can meet in the change. The reader accepts both forms, and drops the number at
the next change of the protocol. The 58 files with `FYAIEM_UNKNOWN` get a true
name later, in small patches, since this changes messages that a user sees.

**D4** has one trap. Today the trace opens at the first record. If fyai opens it
in `main()`, a record from before that point is lost. Open it as the first step
of `main()`, before the options are read.

The draft of the interface:

```c
struct fydg;

enum fydg_severity {
	FYDG_DEBUG, FYDG_INFO, FYDG_NOTICE, FYDG_WARNING, FYDG_ERROR,
};

struct fydg_cfg {
	FILE *fp;			/* NULL: standard error */
	unsigned int mask;		/* 1u << severity; 0: the default */
	bool source;			/* show file, line and function */
	bool immediate;			/* report at once, collect nothing */
};

struct fydg *fydg_create(const struct fydg_cfg *cfg);
void fydg_destroy(struct fydg *dg);
struct fydg *fydg_muted(void);		/* drops all; never freed */

void fydg_enable(struct fydg *dg, enum fydg_severity sev, bool on);
void fydg_set_source(struct fydg *dg, bool on);
void fydg_set_bare(struct fydg *dg, bool on);

void fydg_raisef(struct fydg *dg, enum fydg_severity sev, const char *domain,
		 const char *file, int line, const char *func,
		 const char *fmt, ...) FY_FORMAT(printf, 7, 8);
void fydg_raise_parse(struct fydg *dg, const char *domain, fy_generic report);

bool fydg_got_error(struct fydg *dg);
bool fydg_pending(struct fydg *dg);
void fydg_reset(struct fydg *dg);
void fydg_drain(struct fydg *dg);
char *fydg_string(struct fydg *dg);
enum fydg_severity fydg_take_drained_max(struct fydg *dg);

typedef void (*fydg_drain_fn)(void *user, fy_generic item);
void fydg_drain_tap(struct fydg *dg, fydg_drain_fn fn, void *user);
void fydg_format_item(FILE *fp, fy_generic item, bool source, bool domain);

/* Transfer to another process. */
typedef bool (*fydg_filter_fn)(void *user, fy_generic item);
fy_generic fydg_take(struct fydg *dg, struct fy_generic_builder *gb);
void fydg_adopt(struct fydg *dg, fy_generic list, const char *origin,
		fydg_filter_fn filter, void *user);

/* The trace. One for the process. */
struct fydg_trace_cfg {
	const char *path;		/* its directory must exist */
	enum fydg_severity level;
	const char *tag;
};
int fydg_trace_open(const struct fydg_trace_cfg *cfg);
void fydg_trace_reopen(void);		/* in a forked child */
void fydg_tracef(const char *kind, const char *fmt, ...)
	FY_FORMAT(printf, 2, 3);

/* A file states FYDG_DOMAIN before it uses these. */
#define fydg_error(_dg, _fmt, ...) \
	fydg_raisef((_dg), FYDG_ERROR, FYDG_DOMAIN, __FILE__, __LINE__, \
		    __func__, (_fmt) , ## __VA_ARGS__)
#define fydg_check(_dg, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fydg_error((_dg), (_fmt) , ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)
```

The caller makes the directory of the trace, so `libfydiag` does not need
`fyai_mkdir_p()`, its only foreign symbol. Then it depends on libfyaml alone.

A domain is a string with the life of the program: a literal. A record that
comes from another process holds its own copy.

**1b. libfyutil.** It takes `fyai_utf8.c`, `fyai_json.c`, `fyai_hex.c`,
`fyai_base64.c`, `fyai_mem.c`, and from `fyai_path.c` the functions with two
users. It has many calls, no state and no design. The
JSON functions have the most users (`fyut_emit_json_string()` in 42 files and
`fyut_parse_json_string()` in 35), so do the rename when few branches are open.

**1c. libfybuf.** 151 lines, with libc only.

| Patch | Change |
| ----- | ------ |
| B0 | `fyai_buf_reserve()` moves the content to the front before it allocates (`doc/potential-bugs.md`, entry 1). Check first that no caller keeps a pointer into the buffer over an append. It can land at any time. |
| B1 | Add `fyai_buf_clear()`. `fyai_transport.c` (`asm_buf`) and `fyai_ws.c` consume the whole buffer, so they only need this. |
| B2 | Add the queue type over the code of B0. |
| B3 | Change the true queues, one commit for each file. |
| B4 | Remove `off` and `consume` from the buffer. |
| B5 | The common steps 2 to 5. |

The true queues of B3:

| Queue | File | What the reader needs |
| ----- | ---- | --------------------- |
| `out` of the HTTP server and the WebSocket client, `to_sock` | `fyai_net.c`, `fyai_netio_flush()` | `iovec` |
| `program_out` | `fyai_transport_server.c` | `iovec` |
| `pending` | `fyai_terminal_session.c` | `iovec` |
| `in` | `fyai_httpd.c`, `fyai_ws_client.c` | `pullup` of a head or a frame |
| `lines` | `fyai_remote_http.c` | `find` of a byte, then `pullup` |
| `err` | `fyai_claude_cli.c` | keeps the last bytes as text |

`err` is not a queue but a tail with a limit. A `fybuf` with a call that drops
its first bytes by a move is simpler. Decide this in B3.

```c
struct fybuf_queue { struct fybuf priv_buf; size_t priv_off; };

int fybuf_queue_append(struct fybuf_queue *q, const void *data, size_t len);
size_t fybuf_queue_len(const struct fybuf_queue *q);
/* The first contiguous part. @lenp gets its size. */
const void *fybuf_queue_peek(const struct fybuf_queue *q, size_t *lenp);
/* Make the first @len bytes contiguous. NULL: not that many, or no memory. */
const void *fybuf_queue_pullup(struct fybuf_queue *q, size_t len);
/* Fill @iov for writev(). Returns the number of parts. */
int fybuf_queue_iovec(const struct fybuf_queue *q, struct iovec *iov, int max);
/* The offset of @byte from @from on, or -1. */
ssize_t fybuf_queue_find(const struct fybuf_queue *q, size_t from, int byte);
void fybuf_queue_consume(struct fybuf_queue *q, size_t len);
void fybuf_queue_clear(struct fybuf_queue *q);
void fybuf_queue_free(struct fybuf_queue *q);
```

`SSL_write()` has no `iovec` form, so the TLS path uses `peek`. A write that did
not end must be repeated with the same bytes, and not with fewer. The first part
of a chain must therefore not get shorter between two tries. The TLS context of
the server permits the bytes to move between the tries
(`SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER`). That of the client does not
(`doc/potential-bugs.md`, entry 2). N0 corrects this. No program code uses that
client today, so it does not hold up the buffer.

**1d. libfyschema.** 1250 lines, 16 files that include it, 30 test entries. It
takes `fysc_validate()`, `fysc_valid()` and `fysc_report_string()`, and
`doc/schema-validator-plan.md` becomes its reference. Its one foreign symbol is
in `libfyutil`. The bridge to the diagnostics stays with the caller.

**Phase 1 ends when** the four libraries build alone on Linux (glibc and musl),
macOS and Fil-C, the static release of fyai builds with them, and a clean copy
of one of them, `libfybuf`, builds in the wrapper as a submodule. This last one
is a trial of phase 5 with the smallest library.

### 9.4 Phase 2: the I/O stack

Needs open decision 1 of section 11.

**2a. libfyev.**

| Patch | Change |
| ----- | ------ |
| L1 | `struct fyai_loop` becomes opaque, with `create`, `release`, `abandon` and `destroy`. About 66 reads of its fields, in 16 files outside `src/loop`, become calls; most are of `interrupt_pending` and `terminate_pending`. |
| L2 | Move the interrupt, watchdog and terminate state to its own object and header, `libfyev/interrupt.h`. |
| L3 | One owner of the signals in a process, taken by `fyev_signals_claim()`. A second loop runs without signals, and a claim that fails is an error. |
| L4 | `FYAI_EVENT_NO_POOL` becomes a flag of the configuration. |
| L5 | Take the group kill and the pidfd helpers in from `fyai_proc.c`. |
| L6 | The common steps. `fyai_event_test.c` (2677 lines) must lose `fyai.h` first. |

`fyai_ctx_loop()` stays as a wrapper, so its 170 calls do not change.
`fyai_event_fmt.c` is in `src/loop` but formats questions, so it stays in fyai.

Tests that are new: two loops in two threads; a loop with no claim of the
signals; `abandon` in a child while the parent goes on.

**2b. libfynet.**

| Patch | Change |
| ----- | ------ |
| N0 | The TLS client sets the same two write modes as the server, with a test whose server does not read. It can land at any time, and must land before the client on the loop gets a user. |
| N1 | The HTTP server, sockets and the WebSocket client take a loop and a sink in place of the context (3, 5 and 1 calls outside the group). |
| N2 | The TLS functions take the paths and a sink. |
| N3 | The curl pump of P0.6 comes in, with `fyai_httputil.c`, under the option `FYNET_CURL`. |
| N4 | The common steps, and a CI build without libcurl. |

The configuration names the owner of `curl_global_init()`, which is fyai.

**2c. libfyrpc.** `struct fyai_ctx *` leaves the four constructors (22 calls)
and the `add_headers` hook. The frame image, `fyrpc_conn_set_image()`, is an
extension between two copies of fyai; it stays in the library, off by default,
and `FYAI_REMOTE_NO_IMAGE` becomes a flag. An example program, an echo server
with a client over stdio and HTTP, uses the three libraries and one sink.

**Phase 2 ends when** that example shows one cause for a failure, and the later
errors demoted. For a failed HTTP transfer the caller reports the cause, from
the curl code and the status of the request: `libfyrpc` raises nothing, because
only the caller knows if the failure matters.

### 9.5 Phase 3: independent parts

| Library | Needs | Main work | Done when |
| ------- | ----- | --------- | --------- |
| `libfysandbox` | event, diag, P0.10 | The cover variables get a prefix from the caller. The seccomp filter is committed for each architecture. `apply` reports what it enforced. | The tests of denial run on a kernel with Landlock, and fail there if they cannot. |
| `libfyauth` | net, decision 2 | The OAuth flow takes a sink in place of the context, and no longer borrows the curl handle of the model connection to decode a query (5 places). The caller gives the browser and the service name of the stores. | The mock server of the OAuth tests runs without fyai. |
| `libfycmd` | schema, buf, diag | Divide `fyai_cmd.c` in place first: registry, parser, help, completion. The table of handlers and the data of the completion stay. | A small example with its own YAML has options, slash lines, help and completion. |
| `libfymcp`, server | rpc | Move `fyai_mcp_server` and the records of its channel. | A server with one tool passes the server part of the conformance suite. |

`libfycmd` is the largest of these, because its division is a design and not a
move. The example comes first: it states what the registry must give.

### 9.6 Phase 4: the larger parts

**libfybroker.**

1. The Claude and Codex programs become backends that fyai registers.
2. The access policy carries the header as data.
3. Redaction moves in, and the log becomes a tap.
4. The transient builder leaves, with the method of P0.8.
5. A client and a server of different versions refuse each other, with a test.

**libfymcp, client.** Divide `fyai_mcp.c` (9204 lines) inside fyai in this
order, each with no change of behaviour: revisions and connection, catalogue of
tools, authorization, host operations. Start it between two MCP series. The
library is made only when the first three parts call the host through the
operations of section 5.6.

**libfyview.** After P0.9 and P0.10 it needs only the sandbox and helpers.
Its interface is large and young, so it stays a static library of fyai, as
decided. The format of the blobs and manifests gets a written reference, since
two versions of the library must read one store.

### 9.7 Phase 5: publish

For each library that meets section 7.1, in the order of the dependencies:

1. Tag the state in fyai. Make the repository with `git filter-repo` for
   `lib/libfyX/`, and check that it builds and has its history.
2. Release `0.1.0`, with `0.MINOR` as SOVERSION.
3. fyai: replace the directory with a line of `fyai_fy_dep()`, and add the pin
   to the five files that `scripts/update-pins.py` edits. Thirteen more pins in
   five files is too many: first make one file the source of all the pins.
4. fyaiwrapper: add the submodule.

A library is not in both places at any time. A fix during the move goes to the
new repository only.

### 9.8 What to do first

W1, W2 and W3, then P0.1. They do not change the program, they make the state
visible, and each later patch is checked by them. P0.2 to P0.5 are then moves
with little risk. P0.6 to P0.8 and P0.9 with P0.10 are two series that can go
on side by side. B0 is a small correction that does not wait for any of them.

## 10. Checks and risks

Checks for each library in the CI of fyai:

- It links alone as a shared library with `-Wl,--no-undefined`.
- Each public header compiles alone, as C and as C++.
- Each exported symbol has the prefix of the library.
- No file under `lib/` contains `fyai_ctx`, `fyai_cfg` or `getenv(`.
- Its tests use its own harness. Today the tests of the event loop, JSON-RPC
  and HTTP include `fyai.h`, so the tests must be cut as the code is.

| Risk | Answer |
| ---- | ------ |
| `libfyutil` collects everything | The rules of section 3.3. It gets smaller when helpers go to libfyaml. |
| Two copies of a library with process state | Section 4.1. The wrapper CI checks that one copy of each `fydg_` and `fyev_` symbol is in the process. |
| Too many small libraries | Fourteen is the upper limit. `libfyauth` and `libfyschema` are small but have users of their own. Merge before you add. |
| The segmented queue needs an interface change after all | Tests of the queue run with a small segment size once it exists, and no caller reads a field. A check in the CI of fyai looks for that. |
| Lifetime errors when the transient builder goes | ASAN suite for each step, and `assert_valid_generic()`. State the owner in each header. |
| Slower development while interfaces move | `lib/` inside the repository until they settle. |
| A security fix needs several releases | Pins only at the top, and static release builds. State the policy in each README. |
| Static, musl, macOS and Fil-C builds break late | They run in phase 1 with the first libraries. |
| Conflicts with the work in progress on MCP | Divide `fyai_mcp.c` between two MCP series, and not during one. |

## 11. Decisions

Made:

| Question | Decision |
| -------- | -------- |
| Common dependency | libfyaml, for each library of the family. |
| Inside first, or repositories at once | Inside first (section 7.1). |
| First library | `libfydiag`, with the prefix `fydg_`. |
| Small helpers | `libfyutil`. Some go to libfyaml after its 1.0 release. |
| Where the byte buffer goes | `libfybuf`, a library of its own. The present code is good enough for now; a segmented form can come later (section 3.3). |
| Buffer types | Two: `struct fybuf`, contiguous with public fields, and `struct fybuf_queue`, used by calls only (section 3.3). |
| Is there a wrapper project | Yes, `fyaiwrapper` with submodules (section 7.2). |
| How the work starts | First move the components into `lib/` and make their objects opaque, as libfyaml does. They are not libraries yet (section 12). |
| Keywords of the command definitions | `x-fy-*`, for the keywords of the parser and of completion. |
| Help and pages | They stay in fyai. |

Open:

| # | Question | Proposal |
| - | -------- | -------- |
| 1 | Do HTTP, WebSocket, TLS and curl share one library? | Yes, with libcurl as an option. They share the socket code, and JSON-RPC needs all of it. |
| 2 | Are the secret stores in `libfyauth`? | Yes. They are 493 lines with no dependency, too small alone. |
| 4 | Do `libfybroker` and `libfyview` become public? | Deferred. Extract them inside fyai first. |
| 5 | Other names and prefixes | Those of section 3. |

## 12. Progress

The notes on the test suites are in `library-split-tests.md`.

The first pass moves each component into `lib/libfyX/` and hides the structures
of its objects. It does not make a library: there is no CMake project, public
include directory or export list, and `fyai` and `fyai_test` compile the
sources. Files and symbols keep their `fyai_` names. This changes the order of
the common steps of section 9.3: the move comes first, and the project frame
and the rename come later.

### 12.1 Done

| Component | Content now | Patches | Note |
| --------- | ----------- | ------- | ---- |
| `lib/libfydiag` | `libfydiag.h`, `fyai_diag.c` | D1 to D5; `fyai_ctx_diag()` and `fyai_cfg_diag()` of P0.5 | `struct fyai_diag` is opaque. `src/core/fyai_diag.h` keeps the context and configuration macros. The sink holds the settings and the tap of the drain (D2). The domain is a string; a reader also accepts the old number (D3). fyai reads `FYAI_TRACE`, `FYAI_TRACE_LEVEL` and `HOME` in `main()` and calls `fyai_diag_trace_open()` on the sink of the application, after the sink exists and after `raise_stack()`, which can run the program again (D4). The sink keeps the trace and its tap; the library has no writable global. `adopt` takes a filter (D5). It depends on libfyaml only. |
| `lib/libfybuf` | `fyai_buf.c`, `fyai_buf.h` | move only | The fields stay public (section 3.3). |
| `lib/libfyschema` | `fyai_schema.c`, `fyai_schema.h` | move only; the `fyai_sink.h` include of P0.11 | It no longer includes `fyai.h`. It has no object to hide. |
| `lib/libfyutil` | `fyai_path.c` (`fyai_mkdir_p()`), `fyai_utf8.c`, `fyai_base64.c`, `fyai_random.c`, `fyai_json.c`, `fyai_transient.c` | parts of P0.2 and P0.3 | `utils.h` includes `fyai_utf8.h`, so no caller changes. |
| `lib/libfyev` | `fyai_event*.[ch]`, `fyai_loop.h`, `fyai_loop_priv.h`, `fyai_interrupt.[ch]`, `fyai_proc.c` | L1 to L4; `fyai_ctx_loop()` and `fyai_ctx_loop_abandon()` of P0.5; the group kill of L5 | `struct fyai_loop` is opaque. The tests include `fyai_loop_priv.h`. It no longer includes `fyai.h`. The interrupt calls are in `fyai_interrupt.h`; the state stays in the loop component (L2). One component owns the signals, by `fyai_loop_claim_signals()` (L3). `fyai_loop_set_pool()` replaces the read of `FYAI_EVENT_NO_POOL`, which fyai does (L4). |
| `lib/libfynet` | `fyai_curl.c`, `fyai_curl.h` | P0.6 | `struct fyai_curl_pump` is opaque. The app owns it and the model connection borrows it. |
| `lib/libfynet` | `fyai_net.c`, `fyai_tls.c`, `fyai_ws.c`, `fyai_ws_client.c`, `fyai_httpd.c` | P0.4, N1, N2 | They take a sink, and the loop is required. The HTTP server and both WebSocket clients are opaque. `struct fyai_netio` and `struct fyai_ws` stay public: they are values that a caller embeds. |
| `lib/libfyrpc` | `fyai_jsonrpc.c`, `fyai_jsonrpc.h` | P0.7, P0.8, 2c | A constructor takes `struct fyrpc_cfg`: the sink, the loop, the transient builder and the image mode. fyai makes it with `fyai_jsonrpc_cfg()`. |
| `lib/libfyrpc` | `example/fyai_rpc_echo.c` | 2c | The example of section 9.4: an echo server and its client over stdio and HTTP, with one sink. A call to a closed port gives one cause, which the caller reports from the curl code; the later error is demoted. It runs as `libfyrpc/example/echo`. |

For P0.8, a request owns its result and error data, and a connection owns the
builders that encode and parse. The callers that read a value after they
destroy the request now copy it first: two in `fyai_mcp.c` and one in
`fyai_tool_job.c`. A request or a notification from the peer still goes to the
transient builder of `struct fyrpc_cfg`, because a handler may keep what it
holds.

`tests/sink-only.sh` and `tests/ctx-accessor.sh` also check `lib/`.

P0.1 is done: `tests/lib-edges.py` runs as `fyai/lib_edges` in a Linux build
that is not static or Fil-C, with the groups of `tests/lib-groups.txt` and the
known edges of `tests/lib-edges-allow.txt`. It has no list for macOS.

Checked with the normal Linux build and the full suite: 1633 tests, 4
skipped. Two cases fail now and then under load, as they do without these
changes (`doc/potential-bugs.md`, entries 7 and 8). ASAN ran on the tests that
P0.8, the network layer and `libfyrpc` affect, with no failures. A full Linux
ASAN run at `01364b5d` reported no sanitizer error; its 13 failures came from
a checkout under `/tmp`, and those cases pass from the source tree. A full
macOS ASAN run passed at the same commit. On macOS without ASAN,
`mcp_http_cancel`, `mcp_http_progress` and `nightly_mcp_sse_flood` fail with
and without these changes.

P0.9 is done: the caller of a view resolves the tmpfs list of the profile
(`fyai_view_enter()` in `fyai_shell_sandbox.c`) and gives it to
`fyai_fsview_enter()`.

P0.10 is done, still under `src/sandbox`: the namespace and mount functions
are `fyai_ns_*` (`fyai_ns.h`), with `fyai_ns_linux.c` and `fyai_ns_none.c`. One
`_none` file serves macOS and other systems.

The sandbox is in `lib/libfysandbox`: confinement, namespaces, cover and
orphan tracking. `struct fyai_cover` is opaque, and the caller names the
variables that carry a holder into a child. The processes that a scope keeps
are a `struct fyai_orphans`; `fyai_scope` and `fyai_scope_stop()` stay in fyai,
as do the profiles. The confinement still rewrites `PATH` and `TMPDIR` of the
child, so three `getenv` lines are in `tests/lib-edges-allow.txt`. The Linux
suite passes, and ASAN reports no error on the sandbox, scope, view and shell
cases. On macOS it builds, and the only tests that fail
also fail without these changes: `mcp_http_cancel`, `mcp_http_progress`,
`mcp_http_resume` and `nightly_mcp_sse_flood`, run one at a time.

`lib/libfyauth` has JOSE, DPoP, the OAuth browser flow, the URLs of discovery,
the verification of an ID token and the secret stores. The flow takes a
diagnostics object and no curl handle, and the caller gives the browser program
and the issuer. The `secret` command and its service name, the state files, the
credentials and the subscriptions stay in fyai. `fyai_secret_clear()` is in
`libfyutil`. The Linux suite passes, but for one intermittent case
(`potential-bugs.md`, entry 10), and ASAN reports no error on the auth cases.

`lib/libfycmd` has the definitions, the parser, the usage line, slash lines and
the completion engine. Slash lines and completion share the walk and the
argument table of the parser, so they moved together. The registry is an
argument of each call, and errors go to a diagnostics object. fyai gives the
completion kinds through `struct fyai_cmd_complete_ops`; the remote cache and
the worker query are in those providers. `tests/fyai_cmdline_test.c` uses the
library with a definitions document of its own.

What stays in fyai, and why:

- The handler table, dispatch and presentation. They use the context and the
  sink.
- The help pages and the reference, by decision.
- `fyai_cmd_session_local()`: which slash lines a remote client runs itself is
  a rule of fyai.
- Skills that run as `/NAME`.

Open:

- The completion engine scans the words of a command line by itself, apart
  from the parser. One scanner for both would keep them in step.
- The meta schema and the check of the registry stay in fyai.

`lib/libfydiff` has the unified line diff and its statistics
(`fyai_diff.c`) and the application of patches (`fyai_patch.c`). It was not in
the plan of section 3. Patches raise their errors in a diagnostics object, and
their paths are relative to the working directory. The bounded file reads
moved from `utils.c` to `libfyutil` (`fyai_file.c`), which thus uses
`libfybuf`.

`lib/libfymcp` has the server side of MCP (`fyai_mcp_server.c`), the records
and backlog of a Claude Code channel (`fyai_mcp_channel.c`, whose structure is
opaque) and the protocol constants. The constants still have the names of the
extensions of fyai (`io.github.pantoniou.fyai/...`). The client stays in fyai.
The server part of a conformance suite (section 9.5) was not run.

`lib/libfyview` has the blob store, manifests, the project and its capture,
ignore rules, scratch directories, wire records, and the reading and applying
of a view. The hexadecimal decoder, `fyai_path_beneath()`, `fyai_stat.h` and
the memfd helpers (`fyai_memfd.c`, which were in the host component) moved to
`libfyutil`. The overlay views (`fyai_fsview*.c`) are in it too. They record
the view that the process runs in as `struct fyai_fsview_state`, which the
configuration of fyai embeds, and they take a builder and not the context. The
confinement of a native view is policy of fyai: `fyai_fsview_needs_confine()`
says that the caller must do it. The view runtime and its collection
(`fyai_view_gc.c`) stay in fyai, because they follow branches and turns.
A written reference for the blob and manifest formats is not done.

`lib/libfybroker` has the frames and admission, the messages, the control
channel, the client, the server and the redactor. The server takes a loop, a
diagnostics object and the transfers. fyai registers the Claude Code and Codex
programs as the backend of program profiles, and the transport and wire logs
as a tap (`src/transport/fyai_transport_host.c`). A profile carries the name of
its conversation header as data. The checks of the cgroup and the namespaces of
a sender are private to the broker (`fyai_transport_os*.c`), and the pidfd
helpers moved to `libfyev` (`fyai_pidfd*.c`). A frame of another wire version is
refused, and a transport refuses a control channel of another version. Start-up,
configuration and the verb stay in fyai.

The client in fyai (section 9.6) is divided into files by part, with no change
of behaviour: the code moved as it was, and `fyai_mcp_priv.h` declares what the
parts share. This is not yet the division that a library needs. The parts
still use the structure of a server as one, and the context and configuration
of fyai.

The first host operations are those of authorization (`struct fyai_mcp_host`,
`fyai_mcp_host_ops.h`): the record store, the secrets, the authorization page
and the token refresh. fyai implements them in `fyai_mcp_host_fyai.c`. The
authorization code still reads the configuration and the builders of fyai.

The table also has elicitation (who can be asked, the answers of `--answer`,
the form, the browser) and the preparation of the child of a stdio server,
which confines a command that the model gave. Roots use nothing of fyai. The
client does not do sampling.

Events are behind operations too (`struct fyai_mcp_feed_ops`,
`fyai_mcp_feed.h`). The client keeps the protocol: streams, polls, channels,
the listing of kinds, bound actions and outcomes. The host keeps a feed for
each server: what was seen, the cursors, the window, the routes, the decider
and the conversations. fyai implements it on its event core in
`fyai_mcp_feed_fyai.c`. The sink of conversation routes is still a member of
`struct fyai_mcp`. The name check and the JSON Pointer of the event core are
now in `libfyutil`.

The client no longer takes the context of fyai. Its tools for the model are
in `fyai_mcp_tools.c`, which stays in fyai. Logging, the publishing of tools,
the settings of a connection, images, skills, the removal of a record, the
live view and the hold of a source are host operations.

The settings are `struct fyai_mcp_options`, which the client asks the host
for each time it needs one: the builders, the HTTP pump and the values of the
configuration. `struct fyai_mcp` has the loop, the transient builder, the
diagnostics and the host. The conversation sink is a member of the context.
The client is in `lib/libfymcp`, with `fyai_mcp.h` as its public header. It
stands on `libfyauth`, `libfyschema`, `libfyrpc`, `libfynet`, `libfyev`,
`libfydiag`, `libfyutil` and `libfybuf`, and the dependency test holds that.
The types that it shares with fyai moved down: those of a set of questions to
`fyai_ask_types.h`, those of a token refresh to
`lib/libfyauth/fyai_mcp_oauth_spec.h`. The program of a line source and the
environment are host operations.

At `945f3901`, the Linux ASAN suite passes (1638 tests, a few skipped) and the
musl static build succeeds. The musl build needed one include in
`libfysandbox`, which was made after the ASAN run. Fil-C was not built.

N0 is done: the TLS client sets the two write modes of the server, so the
client on the loop can try a write again from a buffer that moved.

B0 is done: `fyai_buf_reserve()` moves the content to the front before it
grows, when the consumed part is not smaller than the content. It does not
move at each growth, because a small consumed part would then move a large
content again and again. No caller kept a pointer into a queue over an append.

B1 is done: `fyai_buf_clear()`.

B2 is done: `struct fyai_buf_queue` in `fyai_buf.h`, with the operations of
section 9.3 and `fyai_buf_queue_extend()`, which the writers of WebSocket
frames need. `pullup` puts a NUL after the content only when it gives all that
waits.

B3 is done. The queues of the table in section 9.3 were as it says, except for
the following. `fyai_netio_flush()` sends the first part with `peek`, because
TLS has no form of `writev()`, so no caller uses `iovec` yet. `err` of
`fyai_claude_cli.c` stays a buffer, with `fyai_buf_drop_front()`.

B4 is done: `struct fyai_buf` has no `off` and no `consume`. The move to the
front of B0 is now in `fyai_buf_queue_extend()`. `fyai_buf_pending()` stays,
because callers of plain buffers use it.

Each library now has its own test program in `lib/libfyX/test`
(`cmake/unit-tests.cmake`); what is left in `tests/` is in
`library-split-tests.md`, section 3. Its section 4 has the coverage of each
library by its own tests.

The library tests found faults, which are fixed: two ways around the Landlock
carve-out, a wire tap that read past its data, the redaction of overlapping
secrets and of a bearer token with a colon, a descriptor leak, the grace time
of a second orphan sweep, and smaller faults in `libfydiff`, `libfyutil`,
`libfyschema` and `libfydiag`. One limit stays: the names in a denied
directory can be listed, because Landlock rules add up along a path. The
contents stay denied.

**Deferred: a library for the Markdown UI** (`libfymdui`). It is wanted, and
it is set aside until the other libraries are done. It is not in section 3.

As measured: `fyai_markdown.c`, the core, reads `struct fyai_cfg` 197 times,
mostly for the palette, the theme and the terminal, and calls the sink, the UI
adapter and the work stores.

Proposed boundary:

| In the library | Stays in fyai |
| -------------- | ------------- |
| the Markdown renderer, themes and palettes | the work pane and tile frames (UI adapter, agent views) |
| terminal probe, block spacing, Kitty graphics, scroll panels | Markdown images (media and image conversion) |
| | the page files, the sink and the display |

Steps: (1) make the theme and terminal state an object, in place; this is the
large step and it can change what the screen shows. (2) Replace the calls into
the sink, the UI adapter and the work stores with hooks. (3) Move the files.

Open: whether the page engine (`fyai_page.c`) is part of it. The proposal
leaves it in fyai.

Names that had no prefix now have that of their library: `fyut_`, `fynet_`,
`fyrpc_` and `fymcp_`, for each function, type, macro and enumerator that other
code can see. The other names and all file names still start with `fyai_`.
Private names of a source file did not change.

`fyai` links the libraries, static only (`cmake/libraries.cmake`). The public
headers mark their API with `FY_EXPORT`; the `_priv`, `_backend` and `_os`
headers, `fyai_mcp_channel.h` and `fyai_mcp_elicit.h` do not. Symbol hiding is
an option, `FYAI_HIDE_LIB_SYMBOLS`, and it is off by default. A visibility has
no effect in a plain static library, so with the option each library is one
partially linked object in which the hidden symbols are local. A backtrace
does not show their names then. The tests of a library link its objects as
compiled, and `fyai_test` still compiles the
sources itself. `libfybuf` now needs a header of libfyaml.

### 12.2 Left in the moved components

- **libfydiag:** the common steps (D6). The reader of D3 drops the old number
  of the domain at the next change of the protocol. The files that name
  `FYAIEM_UNKNOWN` can get a true domain.
- **libfybuf:** the common steps (B5) only.
- **libfyev:** the common steps (L6) only.
- **libfynet:** `fyai_net.c` and the curl pump need libcurl with no option to
  omit it.
- **All:** the project frame, references, examples and the rename. Each has
  tests of its own (`library-split-tests.md`).

### 12.3 Next

Decided: the events of MCP stay in fyai for now. The client gets hooks for
them, and the event core does not move. The hooks are done (section 12.1).

In this order:

1. **Left in the moved components** (section 12.2).
2. **Frames:** for each library its project, its own tests, a reference, an
   example and the names (section 9.3, common steps;
   `library-split-tests.md`).
3. **Track W and phase 5:** the wrapper, one source of the pins, and publish
   (sections 9.1 and 9.7).

Deferred: `libfymdui` (section 12.1). Also open: the written reference of the
formats of `libfyview`.
