# fyai

`fyai` (pronounced "FYI") is an open-source harness for AI agents, written in
C. It runs the loop around a model: giving it tools, persisting its state, and
confining what it can reach.

`fyai` started as a coding agent and works as a drop-in interactive coding
harness. It also runs headless in scripts, CI jobs, build systems, servers,
and embedded targets—against cloud APIs or models on your own hardware. Four
design properties define it:

- **Provider-independent.** Conversations are stored in a canonical format,
  not a provider's wire format. Switch providers, APIs, or models mid-branch
  with no conversion step.
  Use API keys, existing OpenAI (ChatGPT) subscriptions directly via OAuth, or
  Anthropic subscriptions via the installed `claude` binary.
- **Immutable provenance.** Every prompt, response, tool call, and
  configuration change is written to a content-addressed store and never
  mutated.
- **Local-first and offline-ready.** Any OpenAI-compatible server
  (`llama.cpp`, Ollama, vLLM) works as a first-class provider. No account, no
  sign-in, no telemetry.
- **Kernel-enforced confinement.** Instead of per-call approval prompts or
  LLM-based classifiers, `fyai` confines tools below the model with Linux
  Landlock, namespaces, project overlays, and credential isolation (and
  Seatbelt on macOS).

`fyai` compiles to a single native binary with no language runtime. It builds
with plain CMake, produces static musl binaries for Linux, and packages
cleanly into Yocto Project images.

![fyai reads a file, patches it, builds it, and runs the test](doc/img/demos/coding.gif)

## Architecture and core capabilities

### Stateless invocations and low overhead

Each CLI invocation opens the store, executes a command or a full model/tool
loop, commits the result atomically via compare-and-swap, and exits. No
canonical state lives in memory across invocations. Scripts, CI pipelines, and
build systems invoke `fyai` the same way they invoke `git` or `make`: multiple
processes can operate on the same project concurrently, and `kill -9` leaves
the previous committed state intact.

Because `fyai` mmaps its storage arena directly rather than deserializing
history into heap objects, memory requirements stay small (under 80 MB RSS
for a typical turn, mostly file-backed pages the kernel can reclaim under
pressure, with ~0.1 s CPU overhead per turn).

### Cloud and local models on the same branch

The model and provider live in branch configuration, so you can move a
conversation between providers at any turn—for example, starting on a cloud
model and continuing on a local server when data must stay offline or when
network connectivity drops:

```sh
fyai -m claude-sonnet-5 "review this patch"
fyai --set api=chat-completions \
     --set api_url=http://localhost:8080/v1/chat/completions \
     --set no_auth=true \
     -m local-model "now fix what it found"
```

When consecutive turns stay on the same provider, `fyai` replays the parallel
provider stream verbatim so prompt caching keeps working.

You can also use the subscriptions you already pay for instead of separate API
billing: `fyai auth login` authenticates directly against an OpenAI (ChatGPT)
subscription over OAuth, and `-m claude-code/<model>` uses your installed
Anthropic `claude` binary and its existing subscription login as the model
backend while `fyai` executes all tools, sandboxing, and state tracking itself.

### Immutable provenance

All state lives in a content-addressed, append-only `libfyaml` arena under
`.fyai/`. The store records:

- every prompt, response, and tool call in canonical form alongside the raw
  provider exchange (`fyai dump providers`);
- every state transition as a reflog entry tagged with its operation (`reset`
  and `rewind` append entries rather than deleting history);
- the active configuration, model, and provider for each turn;
- every sub-agent conversation on its own branch (`main/agent:reviewer`);
- optionally, project filesystem snapshots per reflog entry and per-tool-group
  diffs.

References follow git conventions (`main~2`, `main@{3}`), and `fyai root
print` emits a stable read-only handle for scripts and audits.

Because sub-agent branches remain in the store after they finish, you (or the
parent model) can re-address a dormant agent by name later and question its
decisions from its original context rather than a lossy summary.

### Confinement and lockdown

`fyai` intentionally omits per-call permission prompts and permission
classifiers. Users rubber-stamp repeated prompts, and classifiers are fallible
models that can be probed. Instead, `fyai` enforces boundaries outside the
model—either in an external sandbox you provide (container, VM) or via three
composable layers:

- **Sandbox (Landlock / Seatbelt).** Each tool command is restricted to the
  project tree plus explicit path grants, explicit denies, and allowed
  TCP/UDP ports. `.fyai/` is always denied so a model cannot tamper with its
  own record.
- **Project views.** A session or sub-agent executes against a private
  writable overlay (OverlayFS on Linux, cloned directory on macOS). Changes
  stay isolated until you inspect them with `fyai view diff` and merge them
  with `fyai view apply` (with three-way conflict detection).
- **Credential transport (Linux).** A separate `fyai transport` process holds
  API keys and sends provider requests. The agent, sub-agents, and tool
  commands run with no credentials in their environment.

`/session sandbox profile lockdown` confines the tools to the project, with no
network and in a view where the host can make one. The credential transport is
a layer of its own: `/session sandbox layer add transport`.

### Decision models, events, and servers

- **Decision models.** Direct support for fast non-generative decision models
  (such as TypeSafe's Jev) that return choices, ordered scores, or
  probabilities rather than free-form text. Named deciders configure options,
  instructions, and a chat-model fallback when confidence falls below
  `min_probability`.
- **Events.** MCP servers implementing the Events extension (`io.modelcontextprotocol/events`), external
  programs, and command streams deliver events into a durable per-branch inbox
  with routing, credits, and trust levels.
- **Servers and fleets.** `fyai serve` hosts remote and background sessions
  over Unix sockets, SSH, or HTTPS WebSockets. A root project (`fyai init
  --root`) discovers and supervises fleets of nested projects and sessions.

### SDK and editor integration

`fyai` implements the wire protocol of Anthropic's Claude Agent SDK. Any
Python or TypeScript Agent SDK application runs unchanged on `fyai` by
pointing `cli_path` / `pathToClaudeCodeExecutable` at `fyai` (or symlinking
`claude` -> `fyai` earlier on `PATH`):

```python
from claude_agent_sdk import query, ClaudeAgentOptions

options = ClaudeAgentOptions(cli_path="/usr/local/bin/fyai")
async for message in query(prompt="What is in README.md?", options=options):
    print(message)
```

SDK applications automatically gain access to every provider `fyai` supports,
and each SDK session is recorded as an `sdk/<id>` branch in the store. `fyai
acp` exposes the Agent Client Protocol for editors, and every CLI verb accepts
`--output json|yaml`.

## Interactive coding harness

Run `fyai` with no prompt to open the fullscreen terminal UI (or set `display/screen
primary` to preserve terminal scrollback). It works with OpenAI (API keys or
direct ChatGPT subscription OAuth via `fyai auth`), Anthropic (API keys or an
existing Claude subscription through the installed `claude` binary with
`-m claude-code/<model>`), Google, DeepSeek, Fireworks, Meta, OpenRouter,
local servers, and MCP servers.

- **Git-like conversation branching.** Every conversation is a branch with its
  own config, model catalogue, skills, and todo list. Fork, rewind, rebase,
  and merge conversations like source trees.
- **Checkpointed execution.** Durable mode (enabled by default) checkpoints
  each completed tool round along with active background work. After a crash
  or interrupt, `/continue` picks up where it stopped.
- **Terminal session resume (Rex / OSC 7577).** Full support for the Program
  Resume Protocol (OSC 7577) used by [Rex](https://superlogical.com/rex/docs).
  Interactive sessions report `fyai resume <branch>` and their working
  directory with authenticated tokens, so panes restore directly into the same
  session (rejoining live workers or restoring from the store) after a
  terminal restart or reboot.
- **Document-driven UI.** The terminal screen is defined by a user-replaceable
  YAML page document (`data/page.yaml`), with streaming Markdown and Mermaid
  diagrams, interactive tiles for shells and sub-agents, structured questions
  with previews, and palette themes.

See [doc/features.md](doc/features.md) for the complete feature index.

## Tour

The recordings below are generated deterministically with `ninja -C build
demos` against a mock provider. Scripts live in [doc/demos](doc/demos).

### Streaming Markdown, tables, and Mermaid diagrams

Responses render incrementally as they stream: headings, syntax-highlighted
code blocks, width-fitted tables, and terminal-drawn Mermaid diagrams.

![Markdown, a table, and a Mermaid diagram in the terminal](doc/img/demos/markdown.gif)

### Parallel sub-agents

The model can delegate work to concurrent sub-agents. Each runs on its own
branch and renders its live terminal in a work-pane tile.

![Three sub-agents working in parallel tiles](doc/img/demos/agents.gif)

### Shells and `!` commands

Model-launched shell commands and your own `!` commands run side by side in
tiles. Zoom any tile to pass keyboard input directly to it.

![Parallel shells and a bang command in tiles](doc/img/demos/shells.gif)

### Interactive terminal programs

The model can drive PTY programs—editors, REPLs, monitors—by sending
keystrokes and reading the rendered terminal screen.

![The model drives an interactive program](doc/img/demos/terminal.gif)

### Structured questions with previews

When the model needs clarification or a design choice, `ask_user` presents
structured options with optional Markdown and diagram previews.

![A question with options and previews](doc/img/demos/ask.gif)

### Todo panel

Multi-step tasks maintain a branch-scoped task list rendered in a panel above
the prompt.

![The todo panel tracking a four-step task](doc/img/demos/todo.gif)

### Side questions (`/btw`)

`/btw` asks a quick side question on a forked branch in a tile without
interrupting the active turn.

![/btw answers a side question during a turn](doc/img/demos/btw.gif)

### Per-tool diffs and `/undo`

Every group of tool calls records its filesystem diff. `/undo` reverts a tool
group while checking for later edits so it never silently clobbers newer work.

![/undo reverts a group of tool calls](doc/img/demos/undo.gif)

### Branch browser

`/branches` displays conversations as a tree or git graph with a live preview,
and supports creating, renaming, merging, rebasing, and resetting branches.

![The branch browser](doc/img/demos/branches.gif)

### Resume picker

`fyai resume` lists sessions for the current directory with previews, plus
importable Claude Code and Codex sessions.

![The resume picker](doc/img/demos/resume.gif)

### Mid-conversation model switching

Switch models or providers at any turn while keeping the full conversation
history intact.

![Switching models mid-conversation](doc/img/demos/model.gif)

### Model-proposed settings changes

Models can inspect configuration and propose edits. `fyai` shows the proposal
and computed diff side by side for your approval.

![A settings proposal under review](doc/img/demos/settings.gif)

### Lockdown

`/session sandbox profile lockdown` confines tools in one step: restricted
network, and filesystem edits isolated in a private project view until
applied.

![The lockdown sandbox confining tools](doc/img/demos/lockdown.gif)

### Themes

Palette themes with dark and light variants, rendered against either the
terminal background or the theme background.

![Themes](doc/img/demos/themes.gif)

### Document-driven layout

The entire UI is a YAML page document that you can inspect or replace.
`/page review` highlights and labels every region on the live screen.

![/page review labels the regions of the page](doc/img/demos/page-review.gif)

### Session recording and replay

`--cast` records sessions to asciicast with markers for turns and tool calls.
`fyai cast play` replays them with a timeline and marker jumps.

![The cast player](doc/img/demos/cast.gif)

## Quick start

Download a prebuilt binary for Linux x86-64 or macOS arm64 from the
[releases page](https://github.com/pantoniou/fyai/releases), or build from
source:

```sh
git clone https://github.com/pantoniou/fyai
cmake -S fyai -B fyai/build -G Ninja
ninja -C fyai/build
export PATH="$PWD/fyai/build:$PATH"
```

Initialize a project, configure a cloud or local model, and run a task:

```sh
cd your-project
fyai init

# Option 1: API key (environment variable or `fyai secret`)
export OPENAI_API_KEY=...        # or ANTHROPIC_API_KEY

# Option 2: Existing subscriptions (no separate API billing)
fyai auth login                  # OpenAI / ChatGPT subscription directly via OAuth
# or use an Anthropic subscription via the installed `claude` binary:
# fyai -m claude-code/claude-sonnet-5 "inspect this repository"

# Option 3: Local OpenAI-compatible server (llama.cpp, Ollama, vLLM), keyless
fyai config set api chat-completions
fyai config set api_url http://localhost:8080/v1/chat/completions
fyai config set no_auth true

fyai "inspect this repository and propose the highest-value cleanup"
```

With a prompt argument, `fyai` runs the complete loop, commits the result,
prints the final response, and exits. Without a prompt (or with `-i`), it
opens the interactive terminal UI:

```sh
fyai                  # interactive session
fyai resume           # resume a previous session
fyai transcript       # print stored conversation
fyai context          # show context fill and next-request token estimate
fyai list models      # list catalogue models
fyai help branch      # command help
```

Inside an interactive session, slash commands control the session directly:

```text
/model claude-sonnet-5      # switch model for subsequent turns
/session sandbox profile lockdown   # confine the tools: no network, a project view
/help                       # list all slash commands
/<skill>                    # run an imported skill directly
```

## Reference overview

An interactive session runs as a terminal client attached to a local worker
process that owns the model loop, tools, and store; the worker survives
terminal disconnects. An optional `fyai serve` process hosts remote and
background sessions without holding canonical state of its own.

### Conversation state

- **Arena storage.** Content-addressed, immutable `libfyaml` arena in
  `.fyai/arena` with structural sharing; a single atomic root is the only
  mutable state.
- **Durable mode (default on).** Checkpoints every completed tool round along
  with active background work (waits, monitors, commands, sub-agents, queued
  events, session views). Crashed runs retain completed rounds and resume with
  `/continue`.
- **Canonical format.** Conversations are provider-independent; branches can
  switch models, providers, or API grammars at any turn.
- **Per-branch ownership.** Each branch owns its conversation, configuration,
  model catalogue, skills, and todo list.
- **Git-style refs and reflog.** Symbolic refs (`branch`, `branch~N`,
  `branch^^`, `branch@{N}`) survive GC compaction. Every branch maintains a
  reflog so `reset`/`rewind` are reversible; `fyai diff` diffs reflog entries.
- **Concurrency and merging.** `rebase` and `merge` combine append-only
  exchanges (rebase appends after theirs; merge interleaves by timestamp).
  Concurrent writers follow `branch/on_conflict` (`abort`, `rebase`, `merge`,
  or `fork`).
- **Automation handles and portability.** `root print` / `--root` pin exact
  read-only states. `export` / `import` serialize an entire branch (config,
  catalogue, skills, images) as a single Markdown document. Experimental
  import of Claude Code and Codex sessions is also supported.
- **Compaction and inspection.** `compact` summarizes history into a new chain
  (manually or automatically past a context threshold); `/recall` and the
  `history_search` tool search pre-compaction history. `history`,
  `transcript`, `dump`, `stats`, `context`, `query`, `replay`, and `gc`
  inspect and maintain the store.

### Models and providers

- **Wire grammars.** OpenAI Responses, OpenAI Chat Completions, and Anthropic
  Messages.
- **Built-in catalogue.** Covers 9 providers (including Anthropic, OpenAI,
  Google, DeepSeek, Fireworks, Meta, and OpenRouter) with endpoints, grammars,
  context windows, output limits, modalities, and pricing. `catalog update`
  refreshes it in a credential-restricted child process.
- **Subscription backends.** Direct OpenAI/ChatGPT subscription OAuth via
  `fyai auth` (multi-account), and Anthropic subscription support via
  `-m claude-code/MODEL` using the installed `claude` binary while `fyai` runs
  every tool itself.
- **Self-hosted servers.** Any OpenAI-compatible server works via `api_url`
  (with `no_auth: true` when keyless).
- **Attachments and controls.** Image (PNG, JPEG, GIF, WebP) and text
  attachments (`@PATH`, `/attach`, `/image add|paste`, `--image`) stored in
  the arena. Controls for reasoning effort/summary, temperature, forced tool
  choice, structured output, hosted web search, and SDK budgets.
- **Reliability and accounting.** Pre-flight context guard, prompt-cache
  prefix preservation, jittered exponential retry honoring `Retry-After`, and
  provider-reported or catalogue-estimated costs.

### Decisions

- **Decision models.** Native support for TypeSafe's Jev (`typesafe/jev-latest`,
  `decisions-api.dev`, or OpenRouter `openrouter/typesafe/jev-1.14`) returning
  choices, scores, or statement probabilities with confidence—up to 8 parallel
  questions per request in ~250 ms.
- **Named deciders.** Configured in `data/decisions.yaml` / `decisions/*` and
  invoked via `fyai decide`, the `decide` tool, event routes, or `fyai source
  decide`. Supports image inputs and automatic fallback to a chat model when
  probability is below `min_probability` or free-form text is required.
- **Built-in deciders.** Includes `triage`, `yes-no`, `shell-gate`, and
  `triage-fast`.

### Authentication

- **Reference-only API keys.** Keys are referenced by environment variable or
  machine-local secret (`fyai secret`: Linux kernel keyring, macOS Keychain).
  Literal keys are rejected at every configuration entry point.
- **OAuth.** Multi-account ChatGPT subscription login for OpenAI Responses
  (`fyai auth`), plus OAuth for MCP servers: PKCE in a browser, or client
  credentials, workload identity and enterprise-managed authorization without
  one, with DPoP-bound tokens.
- **Credential transport (Linux).** Isolates provider keys in a dedicated
  process so agents and tools execute keyless.

### Tools

- **Files.** `read_file` (line/byte windows), `write_file`, and `apply_patch`
  (unified diff or Codex-style patch envelope).
- **Shell and PTYs.** `exec_command` (timeouts, shell selection, workdir,
  background execution) plus persistent PTY sessions (`shell_input`,
  `shell_output`, `shell_close`). Full-screen/TUI programs return their
  rendered screen rather than raw escape sequences.
- **Async and monitoring.** `monitor` streams line output as events; `wait`,
  `cancel`, `list`, and `time` manage active background work.
- **Interaction and state.** `ask_user` / `ask_parent` (1–4 questions,
  multi-select, Markdown/Mermaid previews, background mode), `todo_write`,
  `settings`, `skill`, `decide`, `history_search`, and `structured_output`.
- **Execution.** Independent tool calls in one response execute in parallel.
  Each tool group records a diff revertible with `/undo`. `fyai tool` runs any
  built-in tool directly from the CLI.

### Sub-agents and skills

- **Sub-agents.** `agent` delegates work to an `agent:` branch (`fork`
  inherits context; `fresh` starts clean). Re-calling an agent by name resumes
  its stored conversation. Supports personas (custom prompt, model, tools,
  typed result schema), concurrent/background runs, live messaging
  (`agent_message`, `agent_input`), live tiles (`/branch attach`), optional
  project views (`project_view`), `/btw` side questions, standalone runs
  (`fyai agent`), and JSON-RPC control (`fyai agent --rpc`).
- **Skills.** Stored on the branch in Agent Skills format (`SKILL.md` plus
  supporting files) via explicit `fyai skill import` (from directories or
  Claude Code); no ambient filesystem scanning. Run directly as `/NAME ARGS`,
  or as a forked sub-agent when `context: fork` is set. Configured MCP servers
  can serve skills too, named `SERVER:NAME` and loaded only after approval.

### Sandbox and project views

- **OS-level sandboxing.** Landlock on Linux (writable/denied paths, TCP/UDP
  port restrictions) and Seatbelt on macOS using shared declarative profiles
  (`dev`, `lockdown`, `build`, `yocto`, `docker`, plus custom inheritance).
  Inspect and test with `fyai sandbox show|profiles|enter`.
- **Namespace isolation.** Private overlay home, extra mounts, sized private
  scratch space, `.fyai/` arena hiding via user namespaces or bubblewrap
  (`fyai sandbox apparmor` generates the Ubuntu 24.04 AppArmor profile),
  exchange-scoped process cleanup (`list daemons`), and environment/fd
  sanitization before `exec`.
- **Session profiles.** `/session sandbox profile dev|lockdown|none|NAME`,
  with `sandbox_on_failure` controlling fail-closed vs. warning behavior.
- **Project views.** Writable project overlays (OverlayFS on Linux, cloned
  directory on macOS) managed via `fyai view
  create|enter|diff|apply|ls|cp|rm|sync|update`. Three-way `apply` detects
  conflicts; `.gitignore` rules filter build artifacts; optional reflog
  tracking lets `reset` rewind project files alongside conversation state.

### Terminal UI

- **Display modes.** Alternate-screen fullscreen or the primary screen
  (rows go to the scrollback), driven by a replaceable YAML page layout
  (`data/page.yaml`, `/page review`).
- **Work pane and live controls.** Tiled live terminals for shells,
  sub-agents, and `!` commands with mouse support, scrollback, zoom, and focus
  cycling. Compact live panel for overflow work, fleet members, and event
  sources. `fyai term` runs arbitrary commands inside fyai's terminal emulator.
- **Rich rendering.** Streaming Markdown, syntax highlighting, width-fitted
  tables, and terminal Mermaid diagrams (`fyai render` renders standalone
  files). Dark/light palette themes.
- **Terminal program resume (OSC 7577 / Rex).** Full reporting support for the
  Program Resume Protocol (`display/resume_report`: `auto`, `off`, `always`).
  Reports `fyai resume <branch>` and the branch directory to Rex and other
  OSC 7577 terminals, clears records on quit or `/background`, retains them on
  disconnect or crash, and strips `OSC7577_TOKEN` from child environments so
  tools and MCP servers cannot forge resume records.
- **Workflow tooling.** Configurable key bindings and chords, prompt
  templates, persistent history, completion popups, shell completions (bash,
  zsh, fish), slash commands for every verb, branch browser (`/branches`),
  resume picker (`fyai resume`), side-by-side approval review panel, and
  asciicast recording/playback (`--cast`, `fyai cast play`).

### Servers, remotes, fleets, and events

- **Servers and remotes.** `fyai serve` (`--daemon`, `--projects`, `--once`)
  serves sessions over Unix sockets or HTTP/HTTPS WebSockets (bearer tokens,
  TLS key pinning). `--remote` targets local sockets, `ssh://`, and
  `http(s)://`. `/background` and disconnects hand live sessions off to a
  server; `fyai session list|kill|send|interrupt|answer` controls them;
  `/split` opens a second session tile on the same branch.
- **Fleets.** Under `fyai init --root`, `fleet
  scan|list|create|start|search|read|attach|tasks|kill` discover and manage
  nested projects. Root sessions supervise members with the `fleet` tool,
  `/session adopt`, `/jump`, `/root`, and the live fleet panel.
- **Events.** MCP Events-extension servers, external attached generators, `fyai
  source lines -- CMD`, and `fyai source decide` feed a durable per-branch
  inbox with routes, credits, trust levels, and replay. Includes a stdlib-only
  Python client (`python/fyai_source.py`).

### Integration, configuration, and build

- **Protocols and front ends.** MCP (Streamable HTTP and stdio, with
  `tool_search` and `mcp_resource`), Agent Client Protocol (`fyai acp`),
  Claude Agent SDK compatibility, `AGENTS.md` / `CLAUDE.md` ingestion, local
  web UI and Electron desktop app, JSON-RPC control, `--output json|yaml`, and
  `fyai schema`.
- **MCP conformance.** As an MCP client, fyai passes every client scenario of
  the official [conformance suite](https://github.com/modelcontextprotocol/conformance)
  0.2.0, for the protocol revisions 2025-03-26 to 2026-07-28 and for each
  extension that the suite tests.
- **Layered configuration.** Schema-validated configuration with per-key model
  access levels (`hidden`, `read`, `review`, `write`), user review of model
  proposals, and `config undo`. `--set`/`--delete` persist by default;
  `--transient` scopes changes to one invocation.
- **Diagnostics.** Trace logs (`fyai log`, `$FYAI_TRACE`), first-error-is-cause
  diagnostics, crash backtraces, and SIGUSR2 state dumps.
- **Build and packaging.** Pure C with CMake/Ninja and minimal dependencies
  (MIT-licensed `libfy*` libraries plus `libcurl`, OpenSSL, and `zlib`).
  Supports dynamic, mostly-static glibc, fully static musl, and memory-safe
  [Fil-C](doc/filc.md) builds on Linux and macOS, with Dockerfiles and
  straightforward Yocto recipes. See [doc/BUILD-HOWTO.md](doc/BUILD-HOWTO.md).

## Documentation

- [Features](doc/features.md): complete feature index
- [User guide](doc/user-guide.md): workflows, configuration, tools, sandbox,
  and commands
- [Command reference](doc/commands.md)
- [fyai on macOS](doc/macos.md): release app/CLI installation and Keychain
  setup
- [Annotated configuration](config.yaml.sample)
- [Changelog](CHANGELOG.md)
- [Branching](doc/branching.md)
- [Exchange scope](doc/exchange-scope.md) and
  [sandbox namespaces](doc/sandbox-namespaces.md)
- [Remote sessions](doc/remote-sessions-sdd.md) and
  [background sessions](doc/fyai-background-sessions-sdd.md)
- [Fleets of sessions](doc/fyai-fleet-sdd.md)
- [Terminal program resume (OSC 7577 / Rex)](doc/terminal-program-resume-sdd.md)
  and [user guide setup](doc/user-guide.md#resuming-after-the-terminal-restarts)
- [Filesystem views](doc/agent-filesystem-views-sdd.md)
- [Transport isolation](doc/agent-transport-isolation-sdd.md)
- [Sub-agent protocol](doc/agent-protocol.md) and
  [fork model](doc/agent-fork-model.md)
- [Build how-to](doc/BUILD-HOWTO.md): dependencies, CMake options, static
  builds, web UI, and desktop app
- [Fil-C builds](doc/filc.md)
- [System requirements and design](doc/srd/fyai-srd.md)

## Status and license

`fyai` is under active development; interfaces and on-disk formats may still
change before 1.0. Unit tests and PTY-driven functional tests against a mock
provider cover the store, branching, event loop, terminal UI, tools, OAuth,
and MCP.

Licensed under the [MIT License](LICENSE).
