# Changelog

## Unreleased

### Changed

- **Event sources use the MCP Events extension.** The `fyai/events` extension
  of 0.5.3 is gone: a source is an MCP 2026-07-28 server with
  `io.modelcontextprotocol/events`. The `cursor_file` and `ping` settings are
  removed; fyai stores the cursor in the branch, and `heartbeat` sets the
  heartbeat. `mcp/protocol` now defaults to `auto`.

### Added

- Show the active subscription and its limits in the footer of the input
  pane. Report the usage of a Claude subscription through the Claude Code CLI,
  and show reset times in the local time zone.
- Show the limits of a ChatGPT subscription through the Codex CLI, when it is
  signed in to the same account.
- **`catalog refresh`.** `fyai catalog refresh [PROVIDER]` replaces the
  models of a provider from its model list. Every built-in provider has one;
  the provider API key is used only for a list that needs it.

- **OpenCode Go Responses and Messages.** Go models also work with
  `api=responses` and `api=messages`.

- **OpenCode Go usage.** `fyai auth opencode-go usage`, or `/usage` with a
  Go model, shows the usage windows of the subscription.

- **Clearer provider errors.** A rejected key, a missing entitlement, an
  exhausted allowance, and a context overflow are reported with specific
  diagnostics and not retried. A missing key names its environment variable
  and secret.

- **OpenCode Go provider.** The `opencode-go` provider has its own key,
  `OPENCODE_GO_API_KEY` or the secret `api-key/opencode-go`. Each request
  sends the conversation ID in `x-opencode-session`, directly and under
  credential isolation.

- **Conversation ID of a branch.** Each branch keeps an opaque ID, which
  `branch show` reports. Fork, clear, reset, and import generate a new ID;
  portable exports omit it.

- **MCP conformance.** `-DFYAI_MCP_CONFORMANCE=ON` adds the official
  conformance suite to the tests. To pass it: a legacy HTTP server can send

- **MCP OAuth grants and DPoP.** `auth.grant` takes `client_credentials`,
  `jwt_bearer` and `enterprise`, with no browser; a client can authenticate
  with `private_key_jwt`; tokens are bound with DPoP when the server offers
  it; and a 2025-03-26 server with no resource metadata can be logged in to.

- **MCP conformance.** Every client scenario of the official suite passes.
  `-DFYAI_MCP_CONFORMANCE=ON` adds it to the tests. To pass it: a legacy HTTP server can send
  requests on its GET stream and resume a cut answer, a form can have up to
  16 fields, and OAuth accepts a client ID metadata document, a configured
  client without scopes and the token method that the server lists.

- **Claude Code channel servers.** `mcp/servers/NAME/channel` takes the
  messages of a channel server as events of the kind `channel`, with the
  sender trust and bound actions of any event source. See the user guide.

- **Skills of MCP servers.** fyai hosts the extension
  `io.modelcontextprotocol/skills`. A server skill is `SERVER:NAME`, loads
  only after you approve it, and its files are read on demand and checked
  against their digests. `mcp/servers/NAME/skills` sets approvals and
  overrides, and `skill import mcp:SERVER:NAME` keeps a copy. See
  `doc/skills.md`.

- **The diff of a tool group is an object of the project CAS.** With
  `view/tool_diff`, the turn stores each group diff as a BLAKE3 object in the
  CAS next to the project files. The `tool_text` fragment of the diff records
  its `digest` and `storage`, the call ids of the group that made it (`calls`), and the root hashes of the project states
  before and after the group (`before`, `after`). The inline copy stays for now. Garbage
  collection does not yet root these objects, so one is collectable after the
  age cutoff.

- **Double click in the fullscreen transcript.** A double click on the header
  row of a fenced block copies the block, without its rules and margin. A
  double click on the title row of a tool call shows its group whole (the
  calls of one response that run in parallel, which share one diff), in a
  pane of the terminal host (`display/terminal_host`, tmux or Rex) or, with
  none, in a tile: its command or arguments as they were given, its output
  without the preview limit, and its diff. The pane runs the hidden command
  `fyai -b BRANCH session call CALL`, which finds the call by its `call_id`.
  On a terminal it is a pager that draws the call again on each resize,
  scrolls up, down, left and right, and cuts no row; it follows the size
  through DEC mode 2048 where the terminal supports it. Without a terminal it
  draws once and exits. libfytimui reports the double click as
  `FYTIM_EVENT_DOUBLE_CLICK`; libfymd4c marks the rows of a fenced block
  (`FYMD_RF_ROW_MARKS`) and the transcript view keeps the marks beside its
  rows. The stored head fragment of a call carries its `call` id. The pty
  driver has a `double-click: TEXT` step.

- **`fleet top`, an overview of the fleet.** `fyai fleet top` lists every
  session of the fleet, those that wait on a question first, and answers,
  messages and interrupts them from one screen. It opens panes through a
  host: blocks of Rex (`rex`), tiles of the session that runs it (`tiles`,
  `/fleet top`), or the terminal of the overview (`none`). With `rex` or
  `tiles` it opens a question pane for each session that waits and a watch for
  each that runs, up to `fleet/top/max_panes`, and never moves the keys by
  itself. `fleet pane --view full|compact|question NAME` is what a pane runs.
  `fleet list` gives the open question of a waiting session (`question`: id,
  text, options, since), and `session answer --request ID` answers that
  question only, so an answer typed after another client answered settles
  nothing.

- **`fleet watch`, the fleet as a stream of events.** `fyai fleet watch
  --output json` writes a snapshot of every session, then one event per
  change: `member.added`, `member.removed`, `member.restarted`, `state`,
  `question.opened` and `question.closed`. A `seq` with no gaps numbers the
  events. Each project server pushes its live sessions to subscribers
  (`fyai_fleet_subscribe`), so a change arrives at once. `fleet top` follows
  the same stream. Live rows and `fleet list` carry `generation`, which
  changes with each new worker.

- **`session terminal`.** `fyai session terminal NAME` shows a terminal
  session of a live session (a bang command, a shell of the model) in another
  terminal, such as a pane of tmux or Rex. The program keeps running under the
  session with its sandbox and its record, and the keys typed there reach it.
  Closing that terminal closes the program. A watcher of a session can now
  send the keys, the size and the close of its terminals.

- **Terminals in panes of tmux or Rex.** With `display/terminal_host` set to
  `tmux`, `rex` or `auto`, a bang command and a terminal session of the model
  open a pane of the terminal manager that runs `fyai session terminal NAME`,
  instead of a tile. The transcript names the pane, `/zoom NAME` focuses it,
  and closing it closes the program. A session that no server runs starts one
  for the pane. `fleet top --host` takes `tmux` too. The default, `tiles`,
  does not change.

- **contrib/rex/.** Rex actions open the overview (`fyai_top`) and jump to the
  next question (`fyai_next_question`). There are also a script that opens a
  fleet window and one that labels the overview with its waiting count.

- **Images in the terminal.** On a terminal that draws kitty graphics, the
  interactive UI draws an image attachment inside the bubble of the message
  that was just sent, as unicode placeholder cells, so it scrolls and clips
  like text. A resumed session, `history` and one-shot runs keep the text row.
  fyai sends a PNG as it is. A JPEG, GIF or WebP goes through an external
  converter (`magick`, `convert`, `gm`, `ffmpeg` or `dwebp`, whichever is
  installed) that runs in the background behind a placeholder: see
  `media/convert`, `media/convert_size`, `media/converters`,
  `media/convert_timeout_ms` and
  `media/image_cache_bytes`. The attachment and what the model reads do not
  change. The pty driver has a `graphics` key for tests. `fyai render` draws
  the local images of a document too: an image that is alone on its line,
  and a file that is an image, found by its bytes, is drawn as it is, as
  `kitten icat` does. An SVG and an HTML page are drawn too, through a
  converter (ImageMagick or `rsvg-convert`; Chrome or Chromium).
  The theme says where an image stands: `image.align` is `left`, `center` or
  `right`, and `ember` centres.

- Render standalone local images referenced in assistant answers when they
  resolve inside the working directory. Persisted answers record only the
  target path and BLAKE3 digest, so session replay renders the file only if
  its contents still match.

- `/kill --all` stops the shell sessions, sub-agents, monitors, background
  commands, daemons and model-started event sources at once. `/kill NAME` now
  stops a monitor or background command too, and the model is told.

- **Program status (OSC 7501).** An interactive session tells its terminal
  what it does: working during a turn, blocked while a question waits, idle
  when the turn ends, and a clear when the user leaves. A report is sent only
  when the status changes. The new `program_status` tool lets the model set
  the status (`working`, `blocked`, `done`, `error`, a message and a
  percentage), and the status shows in the header (`{status}` of `display/prompt_top`). A terminal
  that answers the probe without the protocol gets the window title instead.
  Set it with `display/program_status`: `auto`, `osc`, `title`, `both` or
  `off`.
- **Shell sessions in the program status.** Each shell session of the model
  is a child record `shell/NAME`: working while it runs, blocked (question)
  while it waits for input, done when it exits clean or is closed, and error
  when it fails. The records are removed when the session goes.
- **Sub-agents in the program status.** Each sub-agent is a child record
  `agent/NAME`: working while it runs, blocked (question) while it waits for
  input, done when it completes, and error when it fails or is interrupted. A
  cancelled agent's record is removed. A sub-agent that calls
  `program_status` shows its message on its live head and in its record, and
  the root's footer is left alone.

- **Sandbox layers.** A layer is a small, named part of a sandbox policy
  (`sandbox_layers`): paths, ports or mounts. A profile lists its layers in
  `layers`, and `sandbox_layer` adds layers to the selected profile.
  Layers apply in order and can widen or narrow: `drop` and `only` remove or
  set ports. `/session sandbox layer add` and `remove` change the layers of a
  session, and `fyai sandbox layers` lists them. The built-in `dev` and
  `lockdown` profiles are made of layers. A layer or a profile can `reveal`
  host paths through a private tmpfs or a denied directory, and keep variables
  with `env`.
- **Sandbox proposals.** The model can propose sandbox layers for review. The
  review shows the composed policy before and after the change. Selecting a
  profile removes the layers of the session.
- **`/session sandbox`.** Shows the sandbox of the session as a stack of its
  layers, with the resulting policy, and groups `profile` and `layer`.
  `/session dev`, `/session lockdown` and `/session yolo` are removed: select a
  profile with `/session sandbox profile`, and turn on the credential transport
  with the `transport` layer. `fyai sandbox show` shows the same stack; `fyai
  sandbox policy` writes the policy as YAML.

### Changed

- **The inline screen is gone.** `display/screen` takes `primary` or
  `fullscreen` (the default); every screen is a page. The primary screen
  sends rows to the scrollback only when they overflow the region.
- **Shell session blocks stand once.** The last screen of an ended shell
  session is no longer written to the terminal a second time.

### Fixed

- **Linux advice on macOS.** Hosts without namespace covers no longer report
  that the arena cannot be hidden or suggest AppArmor, bubblewrap or user
  namespaces. The network warnings name the limit of the host sandbox, not
  Landlock.
- **A pinned provider got the URL of another provider.** A model pinned to a
  provider other than its canonical one, such as `openrouter/MODEL`, was sent
  with its key to the canonical provider or to the built-in OpenAI endpoint.
  The request now goes to the endpoint of the pinned provider. A URL that the
  catalogue derived for another provider is replaced, with a notice.
- **A persona model went to its provider with the prefix.** A persona model
  such as `copilot/MODEL` was sent as `copilot/MODEL`, and a provider that
  offers `MODEL` refused it. The wire id of the offering is now sent.
- **Bind mounts from a private tmpfs.** A sandbox mount whose source is below
  `/run`, `/tmp` or another private tmpfs failed with the default exchange
  scope. A proposed mount whose target does not exist is now refused.
- **A model could approve an approval of another session.** `fleet answer`
  and `session answer` settled any open question, including the review of a
  settings change. An approval is now answered only in its session.
- **DNS in the sandbox.** The `runtime` layer hid the target of
  `/etc/resolv.conf` on hosts where it is a link into `/run`.
- **SSH in the sandbox.** The `ssh` layer only opened port 22. It now passes
  the ssh agent and `known_hosts`, and works with system ssh configuration
  drop-ins.

- The short result under the input goes when a line is submitted, even when
  no frame showed the line in the input first.
- A remote client keeps the status and diagnostics it drew before any turn
  across history syncs, and a reply that a restart split is no longer lost.
- The command of a monitor or a shell call stops when fyai is killed, instead
  of running on with nothing to take its output or enforce its time limit.
- fyai no longer signals the process group of pid 1 or less. Such a call
  signals every process of the user and can end the desktop session.
- A server takes the pid of an adopted worker from its socket. A worker in a
  PID namespace of its own named itself by a pid that is another process on
  the host, which the server then signalled at idle and close.
- **Build with an old libfyaml installed.** The pkg-config fallback accepted a
  libfyaml older than 1.0, and the build failed. It now requires 1.0 or newer.

## 0.5.3 - 2026-12-07

### Added

- **Terminal program resume (OSC 7577) with Rex support.** Interactive
  sessions running in a terminal that implements the Program Resume Protocol
  (such as Rex) report `fyai resume BRANCH` and the session directory via
  authenticated OSC 7577 sequences (`display/resume_report`: `auto`, `off`,
  or `always`). After a terminal restart or reboot, the pane resumes the live
  worker session or restores it from the store. Records are cleared on quit
  or `/background`, retained on terminal disconnect, and `OSC7577_TOKEN` is
  removed from the environment at startup so child processes cannot inherit
  it.
- **Decision models and named deciders.** Added `fyai decide`, `/decide`,
  the `decide` model tool, and `fyai source decide` for structured decisions
  using TypeSafe's System One API (including OpenRouter catalogue models) or
  chat-model fallbacks with `tool_choice`. Supports decider chains, tool
  steps, scores, image inputs, built-in deciders (`triage`, `yes-no`,
  `shell-gate`, `triage-fast`), credential transport integration, and typed
  sub-agent result schemas.
- **Event sources and durable branch inbox.** Implemented the MCP
  `fyai/events` extension for stdio, Streamable HTTP, and server-attached
  external sources (`sources` config registry, `--listen-sources`, and the
  stdlib-only `python/fyai_source.py` client library), along with `fyai
  source lines`, model-started `source_start`, bound event actions, trust
  levels, decider-backed routes, branch-per-conversation routing, and
  `/event` injection. Routed `fleet`, `agents`, `monitor`, and `subagents`
  notifications through the shared event core and added a durable per-branch
  inbox (`fyai inbox list|add`) with per-lane fences, replay cursors,
  staleness/expiry handling, and YAML event cards.
- **Automatic compaction and history search.** Added `compact/threshold`
  (default 60% of the context window, `0` to disable) to compact interactive
  conversations automatically, with the threshold shown next to context fill
  in the footer. Added `/recall` and the `history_search` tool to search
  pre-compaction turns and descendant sub-agent branches.
- **Tool head meters and streamed tool-call indicator.** `read_file` heads
  now display the returned line window as a label and eighth-block bar, and
  `apply_patch` heads show colored `+N -M` line counts, preserved in live
  bands and stored history. Added a live indicator band showing the call
  title and accumulated argument size while the model streams tool-call
  arguments across Chat Completions, Messages, and Responses grammars.
- **Private sandbox runtime and scratch mounts (Linux).** Confined Linux
  tools and project views now cover shared runtime and scratch paths with
  private, configurable-size `tmpfs` mounts.
- **Credential-free interactive sessions.** Interactive sessions stay open
  when the selected provider has no credentials configured, flagging missing
  credentials in the footer and model listings so users can switch providers
  or sign in without restarting.
- **Build how-to and README demos.** Added `doc/BUILD-HOWTO.md` and
  deterministic mock-driven demo recordings (`ninja -C build demos`).

### Changed

- **Incremental tool-group collection.** Tool calls in a parallel group are
  now collected and recorded in the transcript as soon as each call and all
  preceding calls have finished, rather than waiting for the slowest call in
  the group to complete.
- **Cleaner default prompt footer and single-row input chrome.** Removed the
  API grammar and temperature from the default `display/prompt_bottom`
  template (`{api}` and `{temp}` remain available for custom rows), moved
  attached agent state to `{summary}`, and rendered both the header and
  status rows without wrapping so they clip cleanly at the right edge in
  narrow terminals.
- **Scrolled transcript indicator.** Show `scrolled` in the header when the
  transcript view is scrolled back from the live tail.
- **Claude Code reasoning effort.** Added `xhigh` and `max` reasoning effort
  levels and passed `--effort` through to the Claude Code CLI.
- **Terminal view color fidelity.** Inherit the host terminal's palette in
  embedded terminal views and downgrade RGB colors to the nearest 256-color
  index on non-truecolor terminals.
- **Fleet and remote session behavior.** Excluded fleet member projects from
  root turn captures and view diffs, routed `session send --wait` with
  publish acknowledgments, preserved explicit `--config` layers across
  re-derivation, kept idle sessions following their branch, and waited for
  clean worker and source shutdown on `fyai serve stop`.
- **Editor and config helpers run outside the sandbox.** Launch user editors
  and config helpers directly without requiring sandbox grants.
- **Updated `libfyaml`, `libfyvterm`, `libfypalette`, and `libfymd4c` pins.**

### Fixed

- Kept live command cards and output rows visible in split clients until the
  worker stores them, and extended client sync windows back to the start of
  the oldest included exchange so long multi-turn exchanges replay without
  missing tool results.
- Reserved post-render indent columns in `fyai_print_fenced()` so diff rows
  in history do not clip or exceed narrow terminal widths.
- Rendered plain text in the active theme's foreground ink on its ground and
  re-rendered visible transcript rows immediately on `/theme` and other
  configuration changes.
- Rendered tool call titles when no live band was opened, drew recorded tool
  diffs on mirrored displays, and prevented `--cast` files from appearing in
  per-turn diffs.
- Kept resume picker selections visible after refresh, preserved raw session
  names in preview headings, and cleared full rows in the cast player's event
  list.
- Terminated split workers cleanly on `SIGTERM`, closed side-question panels
  at teardown, discarded pending `SIGPIPE` before unblocking, rejected
  provider-only model specs without a model name, and treated unreaped child
  processes as exited when checking pending work.
- Kept `claude-sdk` from writing frames to disconnected clients and accepted
  command records before the UI stream starts.

## 0.5.2 - 2026-11-24

### Changed

- **The catalogue lists the models of the Claude Code CLI.** The key
  `claude_code/catalog_provider` names the provider, `anthropic` by default.
  `/model claude-code/<Tab>` completes its models, and a catalogue name, such
  as `claude-sonnet-5.5`, goes to the CLI as the id of that provider, with
  the context window and output limit of the catalogue.

### Fixed

- After `/compact` the transcript shows the command and the summary. It
  showed an empty user card.

## 0.5.1 - 2026-11-24

### Added

- **The Claude Code CLI as a model backend.** `api: claude-code`, or the model
  `claude-code/MODEL`, runs the installed CLI with its own login, such as a
  Claude subscription. fyai runs each tool call through its own tools, keeps
  one CLI for the exchanges of a session, and starts it again after a crash.
  Under credential isolation the transport runs the CLI, and a sub-agent in a
  view gets the configuration directory of the CLI. See
  `doc/claude-code-backend.md`.
- **Interactive sessions run in a split worker.** The terminal is a client and
  the model, tools and arena are in a local worker. The worker keeps durable
  turns, restarts with the view, and ends when no client keeps it. The client
  has a resume picker, a branch browser, completion from the worker, skills,
  sub-agent tiles, image attachments, and its own prompt history.
- **A fleet of sessions.** `fyai fleet` scans nested projects, lists and
  creates members, and `fleet kill` stops them. A root session supervises
  its members, restarts crashed ones, and queues starts over `fleet/max_live`.
  The `fleet` model tool and `/jump`, `/root`, `/split` and `session adopt`
  work with `PROJECT:BRANCH` names. The fleet panel shows the members and the work.
- **`/title`, `/work-height`, `/tool-display`**, the `title/auto` key, and the
  keys `display/tool_command_lines` and `display/tile_live_rows`.
- **`branch/on_conflict=fork`** keeps the work of a concurrent writer on a new
  branch.
- **`sandbox enter` and `sandbox profiles`**, native macOS confinement and
  project capture, and a seccomp filter for UDP below Landlock ABI 10.
- **Static and Fil-C builds**: scripts, CMake targets that run the cases against
  them, a static build under ASAN, and a Fil-C build in the release.

### Changed

- **The alternate screen is the default page**, and a page can take the whole
  normal screen. Frozen rows of a streaming answer go to the scrollback.
- **Each turn records the project, and tool calls show diffs by default.**
- **The platform code of the host, sandbox and view is in backends.**
- **The catalogue has new models**, among them `gemini-4-neon`.

### Fixed

- A call that ended stays on the screen until its rows commit, and live rows
  render again at a new width.
- Command-line overrides stay when a session changes branch.
- Refresh storage of credentials no longer waits for an active turn.
- The split client no longer stops under UBSAN when a Markdown block ends
  with no text.
- The context figure no longer counts the output allowance as used.
- `/split` passes the provider key variable to the tile when the API key is
  `auto`.

## 0.4.2 - 2026-10-26

### Added

- **A web page for fyai.** `web/` is a fork of the llama.cpp web UI. A small
  bridge (`web/server/bridge.mjs`) runs `fyai claude-sdk` for each turn and
  streams the frames to the page. The page installs as a PWA, and the Electron
  app opens it in a window. See `doc/fyai-web.md`.
  - A conversation is a branch of the project, named as the CLI names it, so a
    session of the CLI is a conversation of the page. An edit or a regenerate cuts
    the branch back before the new turn.
  - The picker lists the models of the catalogue that have a key, with the input
    types and abilities of each. Images go to fyai as attachments, and stored images
    come back with the conversation.
  - The page shows the tools, thinking, usage and task lists of a turn, and
    renders the output of a slash command as Markdown.
  - The bridge requires a token and a known origin. The page settings live in the
    bridge, and a provider key goes to the secret store of fyai, never to the page.
  - Each window of the desktop app is one project, on a fixed port. The sidebar
    names the project, and the app opens another one or a recent one from it.
    `/api/fyai/info` reports the project.
- **`claude-sdk` serves the branch that `-b` names**, and attaches the image blocks
  of a user message.
- **A command in the background ends as a monitor.** The end of the command is
  reported to the model. See `doc/events.md`.

### Changed

- **The default build is Release.**
- **A table is written as Markdown source when `display/markdown` is off.**
- **A plain wait ends on an interrupt or an event**, and the nested loops of a call
  stop on an interrupt. The synchronous MCP call wrappers are gone.
- **The SIGUSR2 dump goes to `~/.fyai/dump.log`.**

## 0.4.1 - 2026-10-24

### Added

- **`list_root`** is a profile key that lets a tool open and list `/`. The `dev`
  profile has it: the package scripts of a build change to `/` and open `.`.
- **The top row of the prompt names the sandbox profile.** The new `{sandbox}` value of
  `display/prompt_top`, which the default row ends with, is ` · sandbox PROFILE`, or
  ` · no sandbox` when nothing confines the tools.
- **`--cast FILE`** records the screen of an interactive session, and replaces
  the environment variable `FYAI_CAST`. The recording leaves out a repeated
  cursor update of an idle page. Its header says what the program knew at the
  start, and its markers say what the program did: requests, the end of a turn,
  tool calls, scopes, and each warning and error. `fyai cast play` opens a
  player with play and pause, steps, marker jumps, a list of markers, a timeline
  and the mouse; `markers` and `info` list the markers and show the header.
  `--cast-compat` writes plain asciicast.
- **A scope for the processes of an exchange.** A program that a tool detaches,
  such as a build server, stays alive for the later calls of the same exchange
  and ends with it. A terminal session, a monitor or a background sub-agent keeps
  the scope while it lives. A host with no namespace tracks the processes and
  stops them instead. The result of a call says when it left a process.
  `sandbox_scope` chooses `exchange`, `session` or `call`, and `list daemons`
  names what a scope holds. See `doc/exchange-scope.md`.
- **`sandbox_grace_ms`** sets the time that the processes of a scope have to stop
  after SIGTERM.
- **A home of its own for the tools, and mounts in a profile.** A sandbox profile can
  set `home: {private: true}`. A new tree is mounted over the real home in the
  namespace of the tool, so `HOME` and the paths under it are unchanged, and the
  tool sees only the tree. `copy` names files and directories of the real home, such
  as `~/.bashrc` or `~/.config/nvim`, and `env` names variables that hold a path,
  such as `CARGO_HOME`. The tools get a private version of each at the same place. A
  directory is an overlay of the original, so nothing is copied and the original
  never changes; `method: copy` copies it and shares blocks where the file system
  can, with the code of the content store. The paths that the sandbox grants under
  the home, the project among them, stay visible. A path under a `deny` entry is not
  given. `mounts` makes other binds and overlays. A host that cannot make a namespace
  stops the tool: there is no fallback.
- **`view enter --profile NAME`** confines the command by any sandbox profile, as a
  tool of a session under `/session profile NAME` is confined. `--lockdown` is the same
  as `--profile lockdown`. A profile with mounts is not supported in a view yet, and
  stops the run.
- **`expose: [userns]`** in a sandbox profile lets a program make a user namespace of
  its own, as BitBake does for each task. The tool may write `/proc`, with `/proc/sys`
  and the other paths that change the kernel mounted read-only, in a PID namespace.
  The new `build` profile is `dev` with it.
- **The `yocto` profile** is `build` with a private home and a copy of `~/.gitconfig`.
  `~/.netrc` is not in that home, so the readers of BitBake and Poky get "not found"
  and not "permission denied", and a build needs no `HOME` override.
- **`background` for `exec_command`** starts the command detached: a session of its own,
  `/dev/null` for standard input, output and error, and the call returns at once. The
  command lives for the exchange, like any process that a tool leaves, and `list daemons`
  names it.
- **A daemon can be named and stopped.** `name` on a `background` call labels the daemon
  in `list daemons`. `cancel` and `/kill` stop it by its label or its pid, with SIGTERM
  and SIGKILL after `sandbox_grace_ms`.
- **`sandbox_on_failure`** says what happens when the sandbox cannot be set up on the
  host, as when a profile makes mounts and user namespaces are not allowed. `warn`, the
  default, reports the cause one time and runs the tool without the sandbox. `fail`
  stops the tool and says why. A host with no AppArmor profile for fyai thus still works.

### Fixed

- **A failed turn keeps its work.** An error in the tool loop no longer drops
  the whole turn: the steps up to the last complete tool round are stored. A
  tool call that returns no result gets a tool error, and the turn continues.
  The log of a fullscreen session shows the rows that report errors first.
- **A monitor ran for the limit that it was given.** A monitor can ask for 30
  minutes, but its command ran under the 10 minute ceiling of
  `shell/max_timeout_ms` and ended early, which the model could not tell from the
  limit it had asked for. The ceiling no longer applies to a monitor, and the end
  of a monitor that reached its limit names the limit.
- **A program that draws on a pipe.** A command with no terminal can still send
  control sequences, as a build tool does for its progress. The result is now
  what the screen of those sequences shows, and not the bytes. Output that does
  not draw is unchanged.
- **A process of a scope was killed when the run ended.** The run ended at once
  and the kernel ended the namespace with SIGKILL, so a build server could not
  save its state and left a stale lock. The run now waits for the processes to
  stop, up to `sandbox_grace_ms`, and waits for no one when none runs.
- **A view removes the work directory that OverlayFS leaves with no mode.** Some
  kernels leave a work directory with mode 0, which not even its owner can open,
  and `gc` then could not remove the runtime of a view. A view that cannot change
  the mode of a directory now stops and gives the cause.
- **Build warnings.** The player of `fyai cast` keeps its time in buffers that
  fit the longest value, and the PTY driver uses `snprintf`, which macOS does
  not deprecate.

## 0.4 - 2026-10-22

### Added

- **Attachments and image input.** Attach images and text files to a message
  with `@PATH` (completed on Tab), `/attach`, `/image add`, `/image paste`
  (clipboard helper), or `--image`. Each provider grammar carries images; an
  attachment shows as a bold reference row on the card. A pinned root refuses
  attachments. Exports carry image bytes as `!!binary` and imports restore
  them. See `doc/media.md`.
- **Claude Agent SDK compatibility.** `fyai` serves the SDK protocol with
  streaming, forks, structured output, hooks, permissions, and per-invocation
  MCP servers. A persona can limit the tools of its agent, and a sub-agent
  relays its tool calls and steps to the parent.
- **ACP.** Editor protocol support for v1 and v2.
- **MCP.** Deferred discovery and resource access.
- **Web page and desktop app.** A chat page (imported from the llama.cpp web
  UI) served by a local bridge that streams `fyai` turns, plus a desktop
  window for Linux and macOS with the native static `fyai` bundled. CMake
  targets build and install the page and the app; CI builds the releases. The
  page takes its slash commands from the `schema` verb and lists only models
  that have a credential.
- **`settings` tool.** The model can read, select, and export the
  configuration and the catalogue, and propose changes for review. The user
  keeps or reverts them. Each configuration key carries an `x-fyai-model`
  access level (`hidden`, `read`, `review`, `write`).
- **`list` command** now covers live shells, sub-agents, waits, monitors, and
  questions.
- **Terminal UI.** A log of results with levels in a small panel that expands
  to a popup; a maximize button that gives a tile the whole page; a prompt
  mark and waiting lines while input is queued; `display/idle_poll_ms`.
- **Turn control.** A turn reports why it stopped and can stop at a cost; a
  turn can answer with structured output; `branch` can start a fresh session
  from a branch.
- **Sandbox cover.** A sandboxed tool hides the project arena in a mount namespace,
  so it can create files in the project root. `sandbox_cover` chooses how: a user
  namespace of the tool, a bubblewrap holder that the tool joins, or none. On Ubuntu
  24.04 and later, which restrict user namespaces, fyai says at the start what to do:
  `fyai sandbox apparmor | sudo tee /etc/apparmor.d/fyai` (a new command that writes
  an AppArmor profile for the binary that runs), or install bubblewrap with its AppArmor profile.
- A session that runs in a view applies the view to the project when it ends from
  an idle prompt and no path conflicts (`view/apply_on_exit`). A new session
  refuses to start while the view holds a change that the project does not have.
- `FYAI_CAST` records a terminal session; the mock provider is served by a
  hidden `fyai` verb.
- `patch` accepts a unified diff inside the Begin Patch envelope.
- `root` prints its handle as text.
- `reasoning` effort and summary accept `none`, which sends no field.

### Changed

- **Sandbox profiles.** `sandbox_profile` names a profile, and the profiles are
  data: the `sandbox_profiles` key of `config.yaml.sample` holds `dev` and
  `lockdown`, so a new arena stores them and `config show` lists them, and the
  key takes more (`extends`, `deny`, `allow`, `network`, `view`). Paths may use `{{hostname}}`, `{{os}}`,
  `{{arch}}` and `{{host_specific}}`. `dev` is the new default: the project,
  the toolchains and package caches of the user, and TCP to ports 80, 443 and
  9418 (git and registries). `dev-view` is `dev` with the session in a view. `/session profile [NAME]` lists or selects a
  profile and restarts the session; `/session dev` selects `dev`. A profile may
  carry `view: true`: the session then runs in a view of the project, and a
  switch to a profile without one applies the view to the project first and
  refuses on a conflict. PATH keeps
  only the directories that the sandbox grants reach.
- The warning that TCP or UDP egress remains open on an old kernel appears
  once for each process, not at each tool call.

- Configuration and catalogue paths escape `/` and `~` as `~1` and `~0`.
- Model changes persist and show effective YAML diffs; sourced catalogue
  changes are reviewed before commit.
- `api_url` is derived from the grammar when it names another grammar, and
  the grammar stays with the endpoint that speaks it.
- A verb that sends no model request no longer resolves the model; it starts
  faster and needs no credential. Large embedded documents load from a
  prebuilt image, and the embedded data is checked once at build time.
- A signed-out login counts as no login, and an interactive resume works
  without API credentials.
- The shell tool accepts `cmd` as the command and rejects a call without one.
- The shell tool runs bash where the system has it, and else `/bin/sh`, so the
  model meets one dialect on every host. `shell/shell` still chooses another.
- The mostly-static build is shared between hosts, Docker, and CI, and the
  glibc baseline is selected by architecture.

### Fixed

- `--version` printed a stale value because an ignored `.tarball-version` file
  overrode the git version, and a snapshot version string failed CMake's
  `project(VERSION)` check. CMake now keeps the full string for display.
- A closed shell no longer leaves a wait pending; a failed JSON-RPC write
  reports no output.
- A configuration value that a layer repeats is kept.
- A tool title row cannot be read past its end; a tile title that is cut keeps
  its text; a patch that does not parse gets a title row.
- Page slot ids no longer overflow the slot buffer, and skill path building
  checks lengths.
- Libcurl initialisation moves to the first handle.
- Build fails on a returned address of stack storage; `true` and `false` are
  `_Bool` in every translation unit.

### Documentation

New or updated: attachments, the SDK, ACP, MCP discovery, the settings tool,
declarative state, the web page and desktop app, build targets, the PTY
driver, `FYAI_CAST`, the mock provider, and the `web_fetch` design.
