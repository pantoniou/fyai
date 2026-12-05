# fyai

`fyai` (pronounced "FYI") is a harness for AI agents, written in C. The
harness gives a model its tools, keeps its state, and sets what it can reach.

fyai started as a coding agent and is a complete one. It also runs agents in
scripts, CI jobs, build systems and servers, against cloud models or models
on your own hardware. Four properties define it:

- **Any provider.** fyai stores the conversation in its own canonical form.
  A conversation continues on another provider, API or model at any turn.
- **An immutable record.** fyai writes every prompt, response, tool call and
  configuration change to a content-addressed store and never changes them.
- **Local models.** A llama.cpp, Ollama or vLLM server is a provider like any
  other. fyai needs no account and sends no telemetry.
- **Confinement.** The kernel limits the files and the network of the tools.
  fyai does not ask for approval of each call.

fyai is one native binary with no language runtime. It builds with CMake and
has static builds for Linux.

![fyai reads a file, patches it, builds it and runs the test](doc/img/demos/coding.gif)

## More than a coding agent

### No resident state

Each invocation opens the store, runs one command or one complete model and
tool loop, publishes the result in one atomic step, and exits. fyai keeps no
canonical state in a process. Scripts and build systems run it as they run
git or make. Two invocations can work on one project at the same time, and a
kill does not corrupt the store.

### Local and cloud models on one branch

The model and the provider are part of the branch configuration. Do the
first turns on a cloud model, then continue the same branch on a local
server:

```sh
fyai -m claude-sonnet-5.5 "review this patch"
fyai --set api=chat-completions \
     --set api_url=http://localhost:8080/v1/chat/completions \
     --set no_auth=true \
     -m local-model "now fix what it found"
```

### Provenance

The store keeps:

- each prompt, response and tool call in canonical form, and the raw
  provider data beside it;
- each change of state as a reflog entry with the name of its operation; a
  reset adds an entry and removes none;
- the configuration, the model and the provider of each turn;
- the conversation of each sub-agent on its own branch;
- optionally, the state of the project files in each reflog entry.

A sub-agent stays in the store after it reports. Call it again by name, and
it answers from the context that it had, not from a summary.

### Confinement

fyai has no per-call permission prompts and no permission classifier.
Instead, the agent runs in an external sandbox that you supply, or under
fyai lockdown:

- Landlock limits the paths and the TCP and UDP ports of each tool command.
  The tools cannot reach the `.fyai` store, so the model cannot edit its own
  record.
- A project view holds the changes of a session or a sub-agent in a private
  overlay. You read them with `fyai view diff` and take them with
  `fyai view apply`.
- A separate transport process can hold the provider keys, so the agent and
  its commands run with no key.

`/session lockdown` turns on the strongest set that the host supports.

### Decisions, events and servers

- **Decision models** return a choice, a score or a probability, not text.
  A decider names the options, the instructions and the model, and falls
  back to a chat model when the probability is too low.
- **Events** from MCP servers, external programs and command output reach a
  session through a durable inbox, with routes and trust levels.
- **`fyai serve`** hosts remote and background sessions. A root project
  controls a fleet of projects and their sessions.

### Applications

fyai serves the protocol of the Claude Agent SDK. A Python or TypeScript SDK
program runs on fyai when it sets fyai as its CLI path, or when a `claude`
link to fyai comes first on `PATH`. The program then uses each provider that
fyai supports, and fyai stores each SDK session as a branch. `fyai acp`
serves editors over the Agent Client Protocol. Every verb takes
`--output json|yaml`.

## A complete coding agent

fyai reads and changes your project, runs commands in a sandbox, gives tasks
to sub-agents, and draws Markdown, tables and diagrams in the terminal. It
works with OpenAI, Anthropic, Google, OpenRouter and other providers, and
with self-hosted servers.

- **Branches of conversations.** Each conversation is a branch with its own
  configuration, history and reflog. Fork, rewind, rebase and merge
  conversations as you do with code.
- **Change the model at any turn.** When you stay on one provider, fyai
  sends the earlier turns unchanged and keeps the provider cache.
- **No lost work.** fyai stores each completed tool round as a checkpoint.
  After a crash, `/continue` resumes the turn.
- **A terminal UI that is a document.** A YAML page document defines the
  screen, with tiles for live shells and sub-agents, a todo panel, questions
  with previews, and themes.

[All features](doc/features.md) are in one list.

## A tour

The recordings are made with `ninja -C build demos` against a mock provider.
The scripts are in [doc/demos](doc/demos).

### Markdown, tables and diagrams

Answers are rendered as they stream: headings, code with syntax colours,
tables fitted to the width, and Mermaid diagrams drawn in the terminal.

![Markdown, a table and a Mermaid diagram in the terminal](doc/img/demos/markdown.gif)

### Sub-agents in parallel

The model gives tasks to sub-agents. Each one runs on its own branch and shows
its live terminal in a tile of the work pane.

![Three sub-agents work in parallel in tiles](doc/img/demos/agents.gif)

### Shells and your own commands

Long commands of the model and your own `!` commands run side by side in tiles.
Zoom a tile to give it the keys.

![Parallel shells and a bang command in tiles](doc/img/demos/shells.gif)

### Interactive programs

The model drives a program on a terminal (an editor, a REPL, a monitor) by
keys, and reads its screen.

![The model drives an interactive program](doc/img/demos/terminal.gif)

### Questions with previews

When the model needs a decision, it asks. Each option can have a preview,
diagrams included.

![A question with options and previews](doc/img/demos/ask.gif)

### The todo panel

A task of many steps gets a todo list. The panel above the prompt follows the
work.

![The todo panel follows a task of four steps](doc/img/demos/todo.gif)

### Side questions

`/btw` asks a question in a tile while the turn continues.

![/btw answers a side question during a turn](doc/img/demos/btw.gif)

### Diffs and undo

Every group of tool calls shows what it changed. `/undo` takes the change
back, and it does not overwrite changes made after it.

![/undo takes back a group of tool calls](doc/img/demos/undo.gif)

### Branches

`/branches` shows the conversations as a tree or as a git graph, with a
preview. Create, rename, merge, rebase or reset a branch from it.

![The branch browser](doc/img/demos/branches.gif)

### Resume

`fyai resume` lists the sessions of the directory with a preview, and also
the sessions of Claude Code and Codex.

![The resume picker](doc/img/demos/resume.gif)

### Change the model

Continue the same conversation on another model or provider.

![The model changes in the middle of a conversation](doc/img/demos/model.gif)

### Settings that the model proposes

The model can propose a change to its configuration. You see the proposal
and the diff, and you decide.

![A settings proposal under review](doc/img/demos/settings.gif)

### Lockdown

`/session lockdown` confines the tools: no secrets, no network, and the
changes stay in a private view of the project until you apply them.

![The lockdown sandbox confines the tools](doc/img/demos/lockdown.gif)

### Themes

Palette themes with dark and light variants, on the ground of the terminal or
of the theme.

![Themes](doc/img/demos/themes.gif)

### The page is a document

The whole screen is a page document that you can replace. `/page review`
names each area of the live page.

![/page review names the areas of the page](doc/img/demos/page-review.gif)

### Record and replay

`--cast` records a session. `fyai cast play` replays it with a timeline and
jumps between turns and tool calls.

![The cast player](doc/img/demos/cast.gif)

## In depth

Each invocation opens the durable state of the project, runs one command or one
complete model and tool loop, publishes the changes in one atomic step, and
exits. An interactive session is a terminal client of a local worker process
that holds the model, the tools and the store; the worker survives the loss of
the terminal. An optional `fyai serve` process hosts remote and background
sessions without keeping canonical state of its own.

### Conversation state

- Content-addressed, immutable libfyaml arena in `.fyai/arena`, with
  structural sharing. One atomic root is the only mutable value.
- Durable mode (on by default): each completed tool round is a checkpoint,
  with the active background work (waits, monitors, commands, sub-agents,
  queued events, session views). A crashed run keeps its completed rounds and
  `/continue` resumes it.
- Provider-independent conversation content. A branch can continue on another
  model, provider or API grammar.
- Branches each own a conversation, a configuration, a model catalogue,
  skills and a todo list. A branch start point supplies all of them.
- Symbolic references: `branch`, `branch~N` (turns), `branch^^` and
  `branch@{N}` (reflog). No numeric object references: GC can move objects.
- Reflog for every branch. `reset` and `rewind` can be undone; `fyai diff`
  compares two reflog entries.
- `rebase` and `merge` join append-only exchanges. `rebase` puts theirs first.
  `merge` orders exchanges by recorded time. Concurrent writers to one branch
  abort, rebase, merge, or fork onto a new branch (`branch/on_conflict`).
- `root print` and `--root` give a stable, read-only handle for one exact
  state, for automation.
- Export and import of a branch as one Markdown document (configuration,
  catalogue, skills and images included). Import of Claude Code and Codex
  sessions.
- `compact` summarizes a conversation into a new chain, also automatically
  past a context threshold. `/recall` and the `history_search` tool search
  what compaction replaced. `clear` starts over.
- `history`, `transcript`, `dump`, `stats`, `context` and `query` inspect
  state, token use, cost and context fill. `replay` sends the user turns of a
  branch again.
- Session titles written by the model, stored as the branch description.
- `gc` collects the arena and the project storage and bounds the reflogs.

### Models and providers

- Three API grammars: OpenAI Responses, OpenAI Chat Completions and Anthropic
  Messages.
- Built-in model catalogue of nine providers with endpoint, grammar, context
  window, output limit, modalities and prices. Each branch owns its
  catalogue; `catalog update` refreshes it in a child that keeps only the
  credentials it needs.
- The installed Claude Code CLI as a backend (`-m claude-code/MODEL`): it
  uses its own login, and fyai runs every tool itself.
- Self-hosted OpenAI-compatible servers by an explicit `api_url`, with no key
  if the server needs none.
- Image (PNG, JPEG, GIF, WebP) and text-file attachments (`@PATH`, `/attach`,
  `/image add|paste`, `--image`), stored in the arena with the message.
- Reasoning effort and summary, temperature, forced tool choice, structured
  output, and a budget limit for SDK runs.
- The context guard refuses a prompt that cannot fit and shrinks the output
  allowance to fit. Requests keep the provider cache prefix.
- Retry with jittered backoff for transient provider failures, with
  `Retry-After`.
- Cost from the provider when it reports one, else an estimate from the
  catalogue prices.
- Provider web search through hosted tools.

### Decisions

- Decision models: models that are built to decide, not to write, such as
  TypeSafe's Jev. They answer a choice among options, a score on ordered
  levels, or the probability that a statement is true, with probabilities
  and a confidence. One request asks up to eight questions, answered in
  parallel in about a quarter of a second.
- Jev from TypeSafe's own API (`typesafe/jev-latest`), from
  decisions-api.dev, or through OpenRouter (`openrouter/typesafe/jev-1.14`).
  The catalogue lists OpenRouter's decision models.
- Deciders (`data/decisions.yaml`, `decisions/*`): a named choice with its
  options, instructions and model, run by `fyai decide`, the `decide` tool,
  event routes and `fyai source decide`. The options and their arguments map
  to the questions of a decision model. Images can be part of the input.
- A choice under `min_probability`, or one that needs text, goes to a
  fallback decider on a chat model, which is told what the decision model
  chose.
- Ready deciders: `triage`, `yes-no`, and `shell-gate` and `triage-fast` on
  Jev.

### Authentication

- API keys by environment variable or by a machine-local secret
  (`fyai secret`: kernel keyring on Linux, Keychain on macOS). Raw keys are
  rejected at every point of entry.
- ChatGPT subscription login for OpenAI Responses (`fyai auth`), with more
  than one account.
- OAuth for MCP servers, with PKCE and dynamic client registration.
- Credential transport: a separate process holds the keys. Agents and tools run
  without them (Linux, experimental).

### Tools

- File tools: `read_file` (line and byte windows), `write_file` and
  `apply_patch`. A patch can be a unified diff.
- Shell: `exec_command` with a time limit, a choice of shell, a work
  directory, background commands and named terminal sessions on a PTY
  (`shell_input`, `shell_output`, `shell_close`). A program that draws is
  returned as its rendered screen.
- `monitor` for a long-running command. Each output line reaches the model as
  an event.
- `wait`, `cancel`, `list` and `time` for work that the model started.
- `ask_user` asks one to four questions with two to four options each, with
  multiple choice, Markdown and diagram previews, a review step and
  background questions. `ask_parent` is the same for sub-agents.
- `todo_write` keeps a task list on the branch. The terminal UI shows it as a
  panel, and `fyai todo` prints it.
- `settings` reads the configuration and the catalogue and proposes changes;
  `skill`, `decide`, `history_search` and `structured_output`.
- Independent calls of one response run in parallel. Each group of calls
  shows the diff it made to the project; `/undo` takes it back.
- `fyai tool` runs one built-in tool from the command line.

### Sub-agents

- The `agent` tool runs a task on its own `agent:` branch. A forked agent
  inherits the conversation. A fresh agent starts from the task. Calling the
  same name again continues that agent.
- Personas select instructions, reasoning, tools, model and time limit. A
  persona with a result schema returns a typed result.
- Concurrent and background agents, with time, hang, depth and live-count
  limits. `agent_message` and `agent_input` send text to a running agent.
- Each direct sub-agent draws its own terminal in a tile. `/branch attach`
  shows its screen and gives it the keys.
- Optional view for each agent, and `project_view` to review and apply the
  result.
- `/btw` asks a side question on a forked `agent:btw-N` branch while a turn
  runs.
- `fyai agent` runs one transient agent. `fyai agent --rpc` serves it over
  JSON-RPC.

### Skills

- Skills in the Agent Skills format (`SKILL.md` and files), stored on the
  branch and inherited by sessions, branches and agents.
- Import from a directory or from Claude Code; `skill new` and `skill edit`
  in your editor; enable, disable, export.
- `/NAME ARGS` runs a skill. A skill with `context: fork` runs as a
  sub-agent with its own persona, model and tools.

### Sandbox

- Landlock confinement of tool commands on Linux: project grant, extra paths,
  denied paths and TCP and UDP port limits. Seatbelt on macOS with the same
  profiles.
- Profiles as data: `dev` (default), `lockdown`, `build`, `yocto`, `docker`
  (trusted work only) and your own. Profiles can extend each other.
  `fyai sandbox show|profiles|enter` inspects and tries them.
- A private home for tools, with copied files, extra mounts and sized private
  scratch space.
- Cover of the project arena in a mount namespace (user namespace or
  bubblewrap). `fyai sandbox apparmor` writes the AppArmor profile that
  Ubuntu 24.04 needs.
- One scope for the processes of an exchange. A detached process lives until
  the exchange ends, and `list daemons` shows it.
- Children lose credentials and file descriptors before `exec`.
- Session presets: `/session dev`, `lockdown` (credential transport, lockdown
  profile and a session view) and `yolo`.
- `sandbox_on_failure` chooses between a warning and a stop when the sandbox
  cannot be set up.

### Project views

- A view is a private, writable overlay of the project (OverlayFS on Linux, a
  cloned directory on macOS). Changes stay in the view until you apply them.
- `view create`, `enter`, `diff`, `apply`, `ls`, `cp`, `rm`, `sync` and
  `update`. Apply decides each path by a three-way check and reports
  conflicts.
- A whole session, or each sub-agent, can run in a view; `/session push` and
  `pull` move changes between the view and the project.
- `.gitignore` rules keep build output out of diffs and applies.
- Optional project state in each reflog entry, so `reset` rewinds the files
  too.

### Terminal UI

- Fullscreen page with a scrollable transcript, the primary screen, or inline
  mode that keeps the scrollback.
- The screen is a page document (`data/page.yaml`) with layouts chosen by the
  size of the terminal. Replace it; `/page review` names its areas.
- Work pane with one tile for each live shell or sub-agent, with mouse
  controls, scroll, zoom and focus keys. Work with no room gets one row in a
  live panel.
- `!` runs a command of your own in a tile; `fyai term` runs one in a
  terminal that fyai draws.
- Progressive Markdown, syntax highlighting and tables. Mermaid diagrams
  (flowchart, sequence, class, state, ER, Gantt, git graph, pie, mind map and
  more) are drawn in the terminal, also in question previews. `fyai render`
  draws a file.
- Palette themes with light and dark variants, on the ground of the terminal
  or of the theme.
- Configurable keys and chords, prompt templates, persistent prompt history,
  a completion popup, and shell completion (bash, zsh, fish).
- Slash commands for every verb, session settings, and queued input during a
  turn.
- A branch browser (tree or git graph, preview, actions) and a resume picker.
- A review panel for settings proposals and fleet approvals: the proposal
  and the computed diff, side by side.
- `--cast` records a session with markers for turns and tool calls.
  `fyai cast play` replays it with a timeline and jumps between markers.

### Servers, remotes, and fleets

- `fyai serve` (`--daemon`, `--projects`, `--once`) hosts sessions and runs
  remote commands on a Unix socket and optional HTTP/HTTPS WebSocket listeners
  with bearer tokens and TLS key pinning (`remote fingerprint`, `remote rekey`).
- `--remote` targets local sockets (`.`, `PATH`), `ssh://` hosts via
  `remote bridge`, and `http://`/`https://` listeners via `remote relay`.
- `fyai remote connect` attaches to a served session, watches a live session
  with `--watch`, or relays Agent SDK frames with `--protocol sdk`.
- Background sessions: `/background` (and unexpected terminal disconnect) hands
  live work off to a server; `session list`/`kill`/`send`/`interrupt`/`answer`
  manage live sessions; parked idle workers exit after `serve/idle_ms`.
- `/split` opens a second session on the same branch in a tile.
- Fleet operations under a root project (`init --root`): `fleet scan`, `list`,
  `create`, `start`, `search`, `read`, `attach`, `tasks` and `kill` discover
  and control nested projects and their sessions.
- Root sessions supervise members with the `fleet` tool (`fleet/approve`,
  `fleet/max_live`), `/session adopt` and the live fleet panel. `/jump` and
  `/root` switch between fleet sessions.

### Events

- MCP servers with the `fyai/events` extension deliver events to a session,
  with credits, acknowledgements and restart. Each source has routes, a
  trust level and actions that the model can call.
- External programs attach to `fyai serve` or to a session as event
  sources. `fyai source lines -- CMD` makes the lines of a command into
  events, and `fyai source decide` puts a decider in front of a source.
- Fleet, agent, monitor and sub-agent events go through the same core.
- Durable inbox for each branch, with replay and expiry.
- A Python client library (`python/fyai_source.py`) for event generators.

### Integration

- MCP servers over Streamable HTTP or stdio, with `tool_search` and
  `mcp_resource`.
- `fyai acp` serves the Agent Client Protocol to an editor. `fyai claude-sdk`
  is the program behind the Claude Agent SDK.
- Repository instructions from `AGENTS.md` and `CLAUDE.md`.
- Web page and desktop app served by a local bridge.
- JSON-RPC control protocol, `--output json|yaml` on every verb, and the
  `schema` verb for the command and configuration schemas.

### Configuration and operation

- One layered configuration, checked against a schema. Each key has a model
  access level: `hidden`, `read`, `review` or `write`. The model proposes
  changes, and you review them; `config undo` takes a change back.
- `--set` and `--delete` persist by default. `--transient` keeps a change to
  one invocation.
- Trace logs (`fyai log`, `$FYAI_TRACE`), compiler-style diagnostics where
  the first error is the cause, crash backtrace and a diagnostic dump on
  SIGUSR2.
- Native C build with CMake. Dynamic, mostly-static glibc, static musl, and
  memory-safe [Fil-C](doc/filc.md) builds; Dockerfiles for each. Linux and
  macOS. See the [build how-to](doc/BUILD-HOWTO.md).

## Quick start

```sh
cmake -S . -B build
cmake --build build
export PATH="$PWD/build:$PATH"

cd your-project
fyai init

# a cloud provider: a key in the environment, or a ChatGPT login
export OPENAI_API_KEY=...        # or ANTHROPIC_API_KEY, or: fyai auth openai login

# or a local model (llama.cpp, Ollama, vLLM), with no key
fyai config set api chat-completions
fyai config set api_url http://localhost:8080/v1/chat/completions
fyai config set no_auth true

fyai "inspect this repository and propose the highest-value cleanup"
```

With a prompt, fyai runs the complete loop, stores the result, prints the
answer and exits. With no prompt, or with `-i`, it opens the interactive
terminal.

```sh
fyai                  # an interactive session
fyai resume           # continue a session
fyai transcript       # show the stored conversation
fyai context          # context fill and token estimate
fyai list models
fyai help branch
```

## Documentation

- [Features](doc/features.md): the complete list
- [User guide](doc/user-guide.md): workflows, configuration, tools, sandbox and
  command reference
- [Command reference](doc/commands.md)
- [fyai on macOS](doc/macos.md): install the release app and program, and
  store an API key in the Keychain
- [Annotated configuration](config.yaml.sample)
- [Changelog](CHANGELOG.md)
- [Branching](doc/branching.md)
- [Exchange scope](doc/exchange-scope.md) and
  [sandbox namespaces](doc/sandbox-namespaces.md)
- [Remote sessions](doc/remote-sessions-sdd.md) and
  [background sessions](doc/fyai-background-sessions-sdd.md)
- [Fleets of sessions](doc/fyai-fleet-sdd.md)
- [Filesystem views](doc/agent-filesystem-views-sdd.md)
- [Transport isolation](doc/agent-transport-isolation-sdd.md)
- [Sub-agent protocol](doc/agent-protocol.md) and
  [fork model](doc/agent-fork-model.md)
- [Build how-to](doc/BUILD-HOWTO.md): requirements, CMake options and
  targets, static builds, and the web and desktop app
- [Fil-C builds](doc/filc.md)
- [System requirements and design](doc/srd/fyai-srd.md)

## Status

fyai is under active development. Interfaces can change. Unit and functional
tests cover the storage model, branches, the event loop, the terminal UI, tools,
OAuth and MCP.
