# fyai features

This is the list of what fyai can do. The [README](../README.md) shows the
main features in recordings. The [user guide](user-guide.md) and the
[command reference](commands.md) give the details.

## Getting started and running

- **One-shot prompt**: `fyai "task"` runs the full model+tool loop, stores it, prints the answer, exits. Use: `fyai PROMPT`.
- **Interactive session**: No prompt (or `-i`) opens the full-screen terminal UI on a fresh `session/` branch. Use: `fyai`, `fyai -i`.
- **Project init**: Create the arena `.fyai/` in a directory, optionally from a config file. Use: `fyai init [--file F]`.
- **Fleet root init**: Make the directory a fleet root (enables the `fleet` tool). Use: `fyai init --root`.
- **Per-invocation overrides**: Model, branch, project dir, config file, `.env` file, API key, sandbox profile, colour, theme for one run. Use: `-m`, `-b`, `--project`, `-C`, `-e/--env`, `--api-key`, `--sandbox`, `--color`, `--theme`.
- **Transient run**: Keep edits and state of one run in memory only. Use: `--transient`.
- **New conversation flag**: Start a new conversation on the branch. Use: `--new`.
- **Pre-supplied answers**: Answer `ask_user` questions in advance for scripted runs. Use: `--answer`.
- **Image on the command line**: Attach an image to the prompt. Use: `--image FILE`.
- **Resume a session**: Continue a stored (or live) session; picker, by name, `--last`, `--all` dirs. Use: `fyai resume`, `/resume` (`/switch`).
- **Terminal program resume (OSC 7577)**: In a terminal that offers the protocol (Rex), report `fyai resume BRANCH` so the pane comes back in the same session after a restart. Needs a trust rule at the terminal.
- **Sessions per directory**: A session records its start directory; resume offers that directory's sessions first. Use: `resume --all`.
- **Config inherited by new sessions**: A new session takes the config of the branch last updated in this directory.
- **Repository instructions**: `AGENTS.md` then `CLAUDE.md` are folded into the system prompt.
- **Built-in help and man page**: Help for any command/topic/skill, whole reference as Markdown or `fyai(1)`. Use: `fyai help [TOPIC]`, `help --markdown`, `help --man`, `/help`.
- **Help topics**: `refs`, `config-paths`, `api-key`, `events`, … Use: `fyai help refs`.
- **Shell completion**: Bash/zsh/fish completion of verbs, slash words, options, branches, models, config paths, offline. Use: `fyai completion SHELL`.
- **Uniform output formats**: Every verb takes `--output json|yaml`. Use: `--output`.
- **Schema export**: Commands (per surface), config and catalogue schemas as JSON/YAML for front ends. Use: `fyai schema`.
- **Self-hostable Docker builds**: Dockerfiles for a virgin-Ubuntu clone build, FetchContent build and static (mostly/musl) builds. Use: `docker/Dockerfile.{clone,fetch,static}`.

## Models, providers and authentication

- **Three API grammars**: OpenAI Responses, OpenAI Chat Completions, Anthropic Messages. Use: `api`, `/api`.
- **Claude Code CLI as a backend**: `api: claude-code` / model `claude-code/MODEL` runs the installed Claude Code with its own (subscription) login while fyai runs every tool itself; one CLI per session, restarted after a crash; reasoning effort passed through. Use: `-m claude-code/MODEL`.
- **Claude Code models in the catalogue**: `claude_code/catalog_provider` maps catalogue names onto the CLI; `/model claude-code/<Tab>` completes. Use: `/model`.
- **Built-in catalogue**: 9 providers (anthropic, deepseek, fireworks, google, meta, nvidia, openai, opencode, openrouter), ~124 models with endpoint, grammar, context, output limit, modalities, pricing. Use: `fyai list models`, `catalog show`.
- **Per-branch catalogue editing**: Get/set/delete/import/export/edit/validate/reset by JSON-Pointer-style paths. Use: `fyai catalog …`.
- **Catalogue update**: Refresh from providers via a scrape program in a credential-restricted child; in a session it runs in a tile. Use: `catalog update [--provider] [--curated]`.
- **Coding-agent tool catalogue**: List the tools of Claude Code, Codex, opencode. Use: `catalog tools`, `/tools`.
- **Model switch keeps the conversation**: Provider-independent canonical content; continue on another model/provider/grammar. Use: `/model NAME`, `-m`.
- **Model info**: Derived read-only `model_info` (context window, modalities, capabilities, open-weight, arena ranking). Use: `fyai model`, `config get model_info`.
- **Local / self-hosted servers**: Explicit `api_url`, `no_auth` for keyless local servers. Use: `--set api_url=…`.
- **Local program fallback**: A configured local program is left alone for a model it does not serve.
- **API keys by reference only**: `api_key: {type: env|secret|auto}`; raw keys rejected everywhere.
- **Secret store**: Set/status/delete machine-local secrets (Linux kernel keyring, macOS Keychain) without showing values. Use: `fyai secret`.
- **ChatGPT subscription login**: OAuth login (browser or device code, multiple accounts) for OpenAI Responses. Use: `fyai auth login|status|info|usage|accounts|logout`.
- **Status overview**: Model, provider, login, use. Use: `/status`.
- **Reasoning controls**: Effort (`none`…`high`, `xhigh`/`max` for Claude Code) and summary. Use: `/reasoning-effort` (`/effort`), `/reasoning-summary` (`/summary`).
- **Sampling and request knobs**: Temperature, `max_tokens`, `tool_choice` (force a tool), logprobs/top_logprobs, `no_obfuscation`, `response_chain` (previous_response_id). Use: config, `/temperature`.
- **Hosted web search**: Provider-side web search where the endpoint supports it. Use: `web_search: true`.
- **Native provider shell tool**: Use the provider's built-in shell instead of `exec_command`. Use: `builtin_shell`.
- **Retry with backoff**: Transient failures retried with jittered exponential delay, `Retry-After` honoured, shown as a repainted work band. Use: `retry/*`.
- **Context guard**: A prompt that cannot fit is refused before sending; output allowance shrinks to fit.
- **Prompt cache preservation**: Requests keep the provider cache prefix; incremental request building (`request_cache`).
- **Cost estimate**: Cost from provider when reported (OpenRouter), else estimated from catalogue prices and marked as estimate. Use: `fyai stats`.
- **Decision models (Jev) and deciders**: Decision models such as TypeSafe's Jev answer choices, scores and yes/no probabilities in about a quarter of a second, from TypeSafe, decisions-api.dev or OpenRouter. Named deciders (`decisions/*`) map their options onto such a model, with a fallback to a chat model under `min_probability`; ready deciders `shell-gate` and `triage-fast` run on Jev. Use: `fyai decide`, `list deciders`, `list decider-models`, the `decide` tool, `fyai source decide`.

## Conversation state, branches and history

- **Content-addressed immutable arena**: One atomic root is the only mutable value; structural sharing. Use: `.fyai/arena`.
- **Durable mode**: Each tool round checkpointed; crashed runs keep completed rounds and restart waits, monitors, background commands, sub-agents and queued events. Use: `durable` (default on).
- **Continue after a stop**: Run the model on the head with no new message. Use: `/continue`.
- **Branches**: Each owns conversation, config, catalogue, skills, todo list. Use: `fyai branch list|new|delete|rename|show|describe`.
- **Checkout**: Move stored HEAD; in a session a historical ref forks a new `session/` branch. Use: `checkout [-b]`, `/checkout`.
- **Branch for one invocation**: `--branch`, `-b`, `$FYAI_BRANCH`.
- **Symbolic references**: `branch`, `branch~N`, `branch^^`, `branch@{N}`. Use: everywhere.
- **Reflog and undoable moves**: Reset/rewind recorded and reversible. Use: `fyai reset REF` (`rewind`), `list reflog`.
- **Reflog diff**: Compare exports of two reflog entries (default the last op), unified/coloured. Use: `fyai diff [-u]`, `/diff`.
- **Rebase and merge**: Join append-only exchanges; rebase after theirs, merge by recorded time. Use: `fyai rebase`, `fyai merge`.
- **Concurrent writer policy**: `branch/on_conflict`: abort, rebase, merge, or `fork` the concurrent work onto a new branch.
- **Root handles**: Stable read-only handle of one exact state for automation. Use: `root print|show`, `--root HANDLE`.
- **History and transcript**: Render conversation (all/first/last/range, tool detail levels, raw). Use: `fyai history` (`transcript`, `display`), `/history`.
- **YAML dump**: Dump the stored conversation as YAML. Use: `fyai dump`.
- **Compaction**: Per-grammar summary into a fresh chain (Responses native compact endpoint), with hint. Use: `fyai compact [HINT]`, `/compact`.
- **Auto-compaction**: Compact automatically past a context threshold (default 60%); the footer shows the limit beside the fill. Use: `compact/threshold`.
- **Recall / history search**: Search the conversation including what compaction replaced, sub-agent branches, by role; show a turn. Use: `/recall QUERY`, `/recall --turn N`; model tool `history_search`.
- **Clear**: Start a fresh conversation on the branch. Use: `fyai clear`, `/clear`.
- **Session titles**: Model-written title stored as branch description (`--summary` shows a summary), or a literal title; `title/auto` titles new sessions in the background. Use: `/title`, `fyai title`.
- **Textual export/import**: Branch as one Markdown document (config, catalogue, skills, images as base64); pipe between machines. Use: `fyai export`, `fyai import`.
- **Foreign session import**: Import Claude Code and Codex sessions (list, dry-run, auto-detect), also from the resume picker (`f`). Use: `import --from claude-code|codex|auto` (experimental).
- **Replay**: Resend the branch's user turns against current config/tools. Use: `fyai replay`.
- **Stats, usage, context**: Token use and cost, context fill and projection. Use: `fyai stats`, `fyai context`, `/usage`.
- **Arena data query**: Paged, revision-checked row queries against the owning process. Use: `fyai query`.
- **Garbage collection**: Collect arena and project storage, bound reflogs. Use: `fyai gc`.
- **Inbox (durable deliveries)**: Per-branch inbox of deliveries with lanes, fences, replay, staleness notes and `max_age` expiry. Use: `fyai inbox list|add`, `events/stale`, `events/max_age`.

## Attachments

- **Image attachments**: PNG/JPEG/GIF/WebP stored in the arena with the message, carried by every grammar. Use: `@PATH`, `/image add`, `--image`.
- **Clipboard paste**: Attach the clipboard image via wl-paste/xclip/xsel/pngpaste. Use: `/image paste`.
- **Text-file attachments**: Files up to 256 KiB go to the model as text, one row in the transcript. Use: `@PATH`, `/attach`.
- **@-mention completion**: Tab completes paths after `@`; quoting/escaping supported. Use: Tab.
- **Pending attachment management**: List/clear what waits for the next message. Use: `/image list|clear`.

## Model tools

- **File tools**: `read_file` (line/byte windows; `format` hex or base64 for the bytes of any file), `write_file` (`encoding` base64 or hex for bytes), `apply_patch` (unified diff or Begin Patch envelope). Use: tools.
- **Shell**: `exec_command` with time limit, shell/login choice, workdir, output token cap; bash everywhere. Use: tool.
- **Terminal programs on a PTY**: `tty` calls and named terminal sessions the model drives (`shell_input` keystrokes incl. control chars, `shell_output` screen reads, `shell_close`). Use: tools.
- **Screen-aware output**: A program that draws (even on a pipe) is returned as its rendered screen, not bytes.
- **Background commands / daemons**: `background: true` detaches a command; it lives for the exchange; named daemons, `list daemons`, `/kill`. Use: tool.
- **Monitor**: Each output line of a long command reaches the model as an event. Use: `monitor`.
- **Event sources (model-started)**: The model starts an MCP event source and gets its events and bound actions. Use: `source_start`.
- **Wait / poll / time**: Wait for a named thing or a time, poll once; `time`. Use: `wait`, `time`.
- **Cancel and list**: Stop/list sub-agents, monitors, sources, shells, waits, questions, receipts, views. Use: `cancel`, `list`.
- **Ask the user**: 1–4 questions, 2–4 options, multi-select, Markdown/mermaid previews, review step, background questions. Use: `ask_user`.
- **Todo list**: Branch-stored task list with status and priority shown as a page panel. Use: `todo_write`, `fyai todo`, `/todo`.
- **Settings tool**: Model reads config/catalogue (search, select, export) and proposes changes per key access level; user reviews. Use: `settings`.
- **Skill tool**: Model loads a stored skill or its files. Use: `skill`.
- **Decide tool**: Model asks a configured decider for a choice. Use: `decide`.
- **History search tool**: Model searches its own (compacted) history and sub-agent branches. Use: `history_search`.
- **Structured output**: Final answer in a JSON-schema shape; validation errors fed back. Use: `structured_output`.
- **MCP tool search / resources**: Deferred discovery of MCP tools (8 at a time), resource list/read. Use: `tool_search`, `mcp_resource`.
- **Parallel tool calls**: Independent calls from one response run concurrently. Use: `parallel_tool_calls`.
- **Tool-iteration limit**: Stop a turn after N rounds keeping its steps. Use: `max_tool_iterations`.
- **Run one tool from the CLI**: Sandboxed child, JSON args. Use: `fyai tool NAME JSON`.
- **Diff of each tool group**: Every group of tool calls shows what it changed in the project as a diff (full/stat/total/none). Use: `view/tool_diff`, `display/tool_diff_view`.
- **Undo a tool group**: Take back the file changes of the Nth newest tool group with conflict detection. Use: `/undo [N]`.

## Sub-agents

- **Agent tool**: Delegate to a sub-agent on its own `agent:` branch; `fork` (inherits context) or `fresh`. Use: `agent`.
- **Re-addressable agents**: Calling the same name resumes that agent's conversation. Use: `agent`.
- **Background and concurrent agents**: Run without holding the turn; report arrives as a new turn. Use: `agent background:true`.
- **Personas**: Named instructions/model/reasoning/tools/time limit (e.g. `explore`, `review`); a persona with a result schema returns a typed result. Reasoning options that the endpoint or model does not take are dropped with a notice. Use: `agent/personas`.
- **Messaging agents**: Send to a running agent or its parent; give it a line. Use: `agent_message`, `agent_input`.
- **Agent questions to parent**: `ask_parent`.
- **Isolated agents**: Each sub-agent in a private project view; review/apply with `project_view`. Use: `isolated`, `agent/isolation`.
- **Agent time and hang limits, depth and live-count limits**: `agent/timeout_ms`, `hang_timeout_ms`, `max_branch_depth`, `max_live_agents`.
- **Agent blocks**: Each client draws each direct sub-agent with its own theme and width, in a block or a work-pane tile; grandchildren show compact progress.
- **Attach to a live agent**: View an agent's output and send it lines; detach back. Use: `/branch attach|detach`, `/zoom`, `/kill`, `/sessions`.
- **Side questions**: Ask a question during a turn on a forked `agent:btw-N` branch shown in a tile. Use: `/btw QUESTION`.
- **Standalone agent**: Run one transient agent on a task. Use: `fyai agent TASK`.
- **Agent JSON-RPC**: Sub-agent control protocol on stdio. Use: `fyai agent --rpc`.
- **Exec or fork spawn**: `agent/spawn: exec|fork`; Linux re-execs `fyai agent --tool-child`.

## Skills

- **Stored skills**: Agent Skills format (`SKILL.md` + files) stored on the branch, inherited by sessions/branches/agents. Use: `fyai skill list|show`.
- **Import**: From a dir, a dir of skills, or Claude Code (`--claude project|user|plugins|all`); single supporting files with `--into`. Use: `skill import`.
- **Author in editor**: `skill new`, `skill edit [FILE]`.
- **Run a skill**: `/NAME ARGS`, `fyai "/NAME ARGS"`, `skill exec`; Tab completes. Use: slash.
- **Forked skills**: `context: fork` runs as a sub-agent with its persona/model/tools, optionally isolated/background/timeout. Use: front matter.
- **Enable/disable/remove/export/files**: `skill enable|disable|remove|export|files`.
- **MCP server skills**: `SERVER:NAME`, loaded only after approval, files checked against digests; forked and dynamic skills, directory reads. Use: `/SERVER:NAME`, `skill import mcp:SERVER:NAME`, `mcp/servers/NAME/skills`.
- **Argument substitution**: `$ARGUMENTS`, `$N`, `${CLAUDE_SKILL_DIR}`, `${CLAUDE_SESSION_ID}`.

## Interactive terminal UI

- **Screens**: Alternate-screen fullscreen (default), `primary` (whole normal screen, rows go to scrollback). Use: `display/screen`.
- **Program status**: The session reports idle, working, blocked, done or error to the terminal with OSC 7501 (the Program Status Protocol), and shows it in the header (`{status}` of `display/prompt_top`). The model sets it with the `program_status` tool. A terminal without the protocol gets the window title. Use: `display/program_status`.
- **Page document**: The whole screen is a YAML page document (`data/page.yaml`) with layouts (`side`, `band`) chosen by terminal size; user-replaceable. Use: `display/page`, `display/page_layout`, `/layout`.
- **Page review**: Paint and name every area of the live page, or render a sample page. Use: `/page review`, `fyai page review --sample`, `/page show`.
- **Progressive Markdown**: Streaming rendering (line/stream/oneshot), syntax highlighting, width-fitted tables. Use: `display/markdown_mode`.
- **Mermaid diagrams in the terminal**: Flowchart, sequence, class, state, ER, Gantt, gitgraph, pie, XY, mindmap, timeline, kanban, C4; charset and fit options. Use: fenced `mermaid`.
- **Render a file**: Same renderer for any Markdown file/stdin. Use: `fyai render FILE`.
- **Themes**: Palette themes (default `ember:auto`) with light/dark/auto variants, theme ground, table borders, diagram theme. Use: `/theme`, `display/theme*`.
- **Work pane and tiles**: One tile per live shell/sub-agent; layouts auto/columns/stack/main-top/main-left; side panel column on wide terminals; position above prompt. Use: `display/work_*`.
- **Tile mouse controls**: Minimize/maximize/close buttons, scroll bar, wheel scrollback of a tile, click to focus. Use: `display/work_controls`.
- **Zoom / maximize**: Give one tile the pane and keys (`Ctrl-]` back, `Ctrl-T`/`Ctrl-Tab` cycles focus). Use: `/zoom`, `□` button.
- **Live panel**: Compact one-line rows for work that has no room as a tile, fleet members, live MCP event sources. Use: automatic, `display/live_sources`.
- **Bang commands**: `!cmd` runs your own command in a tile, outside the conversation. Use: `!`.
- **Inline tool display**: Show live shell/agent output inline in the transcript instead of tiles. Use: `/tool-display inline`.
- **Tool detail levels**: None/brief/default/full bodies; command rows; preview lines. Use: `/tool-detail`.
- **Queued input during a turn**: Lines typed while busy wait under **pending**; busy prompt mark.
- **Slash commands with prefix matching**: Every verb is also a slash command; unambiguous prefixes; `//` sends a literal slash. Use: `/`.
- **Completion popup**: Tab or automatic popup for commands, args, paths, models, branches, fleet names. Use: `display/completion`.
- **Configurable keys and chords**: Bind keys/chords per mode (prompt/completion/surface); external editor for the prompt (`fytim.edit`). Use: `display/keys`.
- **Persistent prompt history**: Per-project prompt history. Use: Up/Down.
- **Prompt templates**: Top and bottom prompt rows as `{key}` templates (model, effort, sandbox, view, layout…). Use: `display/prompt_top|bottom`.
- **Header and status**: Branch, directory, live work count, `scrolled` marker, context fill with auto-compact limit, sandbox profile, isolation level.
- **Mouse selection and copy**: Fyai-owned selection/copy in fullscreen, wheel/PageUp/PageDown transcript scroll.
- **Result log panel**: Results, notices, diagnostics with levels in a small panel → popup; level filter, clear, header badge; key `fyai.messages.toggle`. Use: `display/notice_output`, `display/command_output`.
- **Branch browser**: Whole-window branch tree (or gitgraph diagram, `g`), filter, preview right/bottom (`p`), info, transcript, reflog, config; actions: create, rename, delete, describe, merge, rebase, reset, attach, stop live agent. Use: `/branches`.
- **Resume picker**: Branch hierarchy with folding, filter, preview, live-session marks (`K` stops), foreign sessions (`f`). Use: `fyai resume`.
- **Question UI**: Questions take the input area: arrows/numbers/space, multi-select, preview pane with diagrams, review page. Use: `ask_user`.
- **Config/fleet approval review**: A proposed change shows the model's proposal and the computed diff side by side in a scrollable panel with Decision choices and an optional reply. Use: settings proposals, `fleet/approve`.
- **Editors in a tile**: `config edit`, `skill edit`, log views run in a work-pane tile. Use: `display/editor`.
- **fyai-drawn terminal**: Run a shell/command in a full-screen terminal emulated by fyai, optional screen dump. Use: `fyai term`.
- **Session settings**: `/markdown`, `/stream`, `/thinking`, `/print-stats`, `/token-extents`, `/transcript-system`, `/work-height`, `/layout`. Use: slash.
- **Reasoning display**: Show/hide model thinking; separators and fences configurable. Use: `/thinking`, `display/*_separator`.
- **Recap on start**: Replay recent exchanges that fit the screen when a session opens. Use: `display/recap_exchanges`.
- **Reload**: Commit and restart the binary on the same branch. Use: `/reload`.
- **Split-worker sessions**: The terminal is a client; model, tools and arena live in a local worker that survives the client.
- **Interrupt**: Escape/Ctrl-C cancel a turn keeping completed steps. Use: keys.
- **Screen recording**: Record to asciicast with fyai markers (turns, requests, tool calls, warnings); `--cast-compat` plain. `/cast start|stop|status`, the key `fyai.cast.toggle` and the red `● rec` of the header (`{recording}`) record a running session. Use: `--cast FILE`, `display/record_file`.
- **Cast player**: Play/pause, step, speed, marker jumps and list, timeline, mouse seek; `--plain` pipe mode; markers/info. Use: `fyai cast play|markers|info`.

## Sandbox and isolation

- **Landlock confinement**: Project grant, extra paths, denied paths, TCP/UDP port limits; seccomp UDP filter below Landlock ABI 10. Use: `sandbox_profile`.
- **Profiles as data**: `dev` (default), `lockdown`, `build`, `yocto`, `docker`, `dev-view`; `extends`, `{{hostname}}`-style templating. Use: `sandbox_profiles`.
- **Inspect/enter profiles**: Print policy, list, run a shell under a profile. Use: `fyai sandbox show|profiles|enter`.
- **Prompt shows the profile**: `· sandbox PROFILE` / `· no sandbox`. Use: `{sandbox}`.
- **Private home and mounts**: Overlay home with copied dotfiles/env paths, extra binds/overlays. Use: profile `home`, `mounts`.
- **Private scratch / tmpfs**: Private `/tmp`-like scratch and hidden runtime paths with sized tmpfs mounts. Use: profile.
- **Exposures**: `expose: [userns]` lets builds (BitBake) make user namespaces. Use: profile.
- **`list_root`**: Allow opening `/`. Use: profile.
- **Arena cover**: Hide `.fyai` and denied paths via user namespace or bubblewrap; AppArmor profile generator. Use: `sandbox_cover`, `fyai sandbox apparmor`.
- **Exchange scope**: Detached processes live for the exchange; grace period; scope exchange/session/call. Use: `sandbox_scope`, `sandbox_grace_ms`, `list daemons`.
- **Sandbox failure policy**: Warn or fail. Use: `sandbox_on_failure`.
- **Session sandbox**: profiles (`dev`, `lockdown`, `none`, your own) and layers. Use: `/session sandbox [show|profile|layer]`, `/session status`.
- **Credential transport (Linux)**: Provider keys held in a separate `fyai transport` process; agents/tools run keyless; egress profiles. Use: `agent/transport_isolation`, `/profiles`.
- **Environment sanitizing**: Children lose credentials and fds before exec.
- **macOS Seatbelt sandbox**: Same profiles enforced with `sandbox_init` on macOS.

## Project views

- **Views**: Private writable overlay (Linux OverlayFS; macOS cloned dir) of the project. Use: `fyai view create|list|show|update|remove`.
- **Review and apply**: Diff (unified/stat) and three-way apply with conflict reports, dry-run, per path. Use: `view diff`, `view apply`.
- **File ops in a view**: `view ls|cp|rm|sync|mount|unmount`.
- **Enter a view**: Run a shell/command in a view, optionally under a profile/lockdown. Use: `view enter [--profile|--lockdown]`.
- **Session in a view**: Whole session isolated, apply on exit, push/pull between view and project. Use: `view/isolate_session`, `/session push|pull`.
- **Ignore rules**: `.gitignore`/exclude and `view/ignore` keep build output out.
- **Project state in the reflog**: Each head move records the project so `reset` rewinds files. Use: `view/track_project`.
- **Fleet members excluded**: Nested member projects are left out of capture and diffs.

## Servers, remote, background sessions

- **Project server**: `fyai serve start|stop|status` (`--daemon`, `--projects`, `--once`, `--log`) on a Unix socket.
- **HTTP/HTTPS WebSocket listeners**: Bearer token, self-signed TLS with key pinning. Use: `serve --listen`, `remote fingerprint|rekey`.
- **Remote targets**: Run any command or the interactive session at a server: `.`, socket path, `ssh://`, `http(s)://`. Use: `--remote TARGET`, `remote bridge|relay`.
- **Connect / watch**: Full-screen client of a served session, watch-only mode, SDK-frame relay. Use: `remote connect [--watch] [--protocol sdk]`.
- **Background handoff**: Leave the terminal while turn/tools continue at the server; automatic on terminal loss. Use: `/background` (`/detach`).
- **Live session control**: List/kill/send/interrupt/answer live sessions. Use: `fyai session list|kill|send|interrupt|answer`.
- **New session in place**: `/session new`.
- **Idle parking**: Parked idle workers exit after `serve/idle_ms`.
- **Split session tile**: A second independent session on the same branch in a tile; forks on the second commit. Use: `/split`.

## Fleets

- **Discovery**: Scan nested projects, list all sessions with states (stored/lost/running/idle/waiting). Use: `fleet scan|list`.
- **Create/start members**: Create a subproject (inheriting config) and start headless sessions with a task. Use: `fleet create|start`.
- **Search/read**: Full-text search of sessions, tasks and recent turns; read last turns. Use: `fleet search|read`.
- **Attach/jump**: Attach a fleet session in this terminal; `/jump` and `/root` to switch; `/jump --split` watches in a tile.
- **Supervision**: Root session's `fleet` tool, approvals, `max_live` queueing, crashed-member restart, adopt user sessions. Use: `fleet/*`, `/session adopt`.
- **Tasks**: Tracked per root session, mark done/dropped/open. Use: `fleet tasks`, `/fleet task`.
- **Fleet panel**: Live member rows with state, title, last answer. Use: `/fleet panel on|off`.
- **Kill**: Stop all live sessions (or under a project). Use: `fleet kill`.

## Events and event sources

- **Event sources over MCP**: MCP servers with the Events extension (`io.modelcontextprotocol/events`, push or poll) deliver events, with a cursor for each type, a window, health and restart. Use: `mcp/servers/NAME/events`.
- **Attached generators**: External programs attach to `fyai serve` or a session listening on a socket. Use: `sources`, `sources_attach`, `--listen-sources`.
- **MCP conformance**: Passes every client scenario of the official suite (0.2.0), at each protocol revision and each extension. OAuth with a browser, client credentials, workload identity or enterprise-managed, and DPoP. Use: `-DFYAI_MCP_CONFORMANCE=ON`.
- **Claude Code channels**: A channel server is a source of the kind `channel`, with sender trust and reply actions. Use: `mcp/servers/NAME/channel`.
- **Line source adapter**: Serve the lines (or schema-checked JSON) of a command as events. Use: `fyai source lines -- CMD`.
- **Decider in front of a source**: Triage events with a decider (drop/route). Use: `fyai source decide`.
- **Routes, trust levels, bound actions**: Per-source routing (incl. branch-per-conversation), trust, actions offered as tools.
- **Built-in sources**: `fleet`, `agents`, `monitor`, `subagents` routed through the event core. Use: `fleet/events`, `agents/events`, …
- **Try an event**: Inject a synthetic event through a source's routes. Use: `/event SOURCE KIND JSON`.
- **Events rendered as folded YAML cards**: Events and MCP tool calls/results shown as folded YAML.
- **Python client library**: Stdlib-only `fyai_source.py` for writing event generators (attach or stdio, tools, credits, reconnect). Use: `python/fyai_source.py`.

## Integrations

- **MCP client**: Streamable HTTP and stdio servers, `mcp__server__tool` naming, startup wait, on/off. Use: `mcp`, `/mcp status|on|off`.
- **MCP OAuth**: PKCE login with dynamic client registration; import pre-registered clients. Use: `/mcp login|logout`, `mcp oauth import-client`.
- **ACP**: Agent Client Protocol v1/v2 for editors, sessions on `acp/` branches. Use: `fyai acp`.
- **Claude Agent SDK compatibility**: Fyai as the CLI behind the Python/TS SDK: streaming, forks, structured output, hooks, permissions, per-run MCP, budgets. Use: `fyai claude-sdk` (hidden verb).
- **Web page (PWA)**: Llama.cpp web UI fork served by a token-protected local bridge; conversations are branches; model picker from catalogue; slash commands from `schema`. Use: `web/`.
- **Desktop app**: Electron window per project, bundles static fyai, Linux and macOS. Use: `web/electron`.
- **JSON-RPC control**: Sub-agent protocol, SDK frames, schema verb. Use: `agent --rpc`, `schema`.

## Configuration

- **Layered schema-checked config**: Branch config, `--config`, `--set`; `--set/--get/--delete` globals.
- **Config verbs**: Show/effective/get/set/delete/import/export/edit/validate/schema/describe/reset/undo. Use: `fyai config …`.
- **Model access levels and review**: `hidden/read/review/write` per key; model proposals: changes/proposals/review/approve/reject/revert/keep. Use: `config changes|proposals|review|approve|reject|revert|keep`, `model_access`.
- **Annotated sample**: `config.yaml.sample` seeds new arenas.

## Diagnostics and observability

- **Trace logs**: Wire, stream, conversation, MCP, transport logs under `.fyai/logs`; key redaction. Use: `fyai log start|stop|clear|view|show`, `/log`.
- **Error trace**: Every diagnostic of every process with spawn/reap records. Use: `$FYAI_TRACE`, `$FYAI_TRACE_LEVEL`.
- **Crash backtrace + symbolizer**: `scripts/fyai-symbolize.sh`.
- **SIGUSR2 dump**: State dump to `~/.fyai/dump.log`. Use: signal.
- **First-error-is-cause diagnostics**: Compiler-style, sub-agent-tagged diagnostics.

## Build and platforms

- **Platforms**: Linux and macOS (arm64 releases: CLI tarball and `fyai.app`); Gatekeeper and Keychain guide. Use: doc/macos.md.
- **Build modes**: CMake/Ninja; dynamic, mostly-static glibc, static musl, Fil-C memory-safe build, static ASAN.
- **Mock provider and PTY driver**: Scenario-driven mock AI server and PTY script runner for tests. Use: hidden verbs.

## Experimental

- Foreign session import (Claude Code, Codex).
- Event sources: the MCP Events extension, attached generators and
  the Python client library can change.
- macOS has no session views, agent views, mounts or network limits.
