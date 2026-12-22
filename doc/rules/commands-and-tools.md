# Commands, tools, and skills

See `doc/command-schema-plan.md`, `doc/tools-yaml.md`, and `doc/skills.md`
for full specifications.

## Commands

CLI verbs (`fyai branch new x`) and interactive slash commands (`/branch new
x`) are a single command defined once in `data/commands.yaml`
(`doc/command-schema-plan.md`). Never add a separate verb table, slash table,
or hand-written argument parser.

- **Schema and surfaces:** `arguments` is a JSON Schema using `x-fyai-*`
  keywords to bind CLI flags and positionals, validated against
  `data/command.schema.yaml`. `surfaces` declares `cli`, `session`, or both;
  handle minor surface differences by checking `call->surface`.
- **Handlers:** A handler `int fyai_cmd_NAME(struct fyai_cmd_call *call,
  fy_generic *result)` receives schema-validated arguments with defaults
  already applied. Read them with `fyai_cmd_arg_str()` /
  `fyai_cmd_arg_bool()` instead of re-parsing or re-validating. Register
  handlers in `cmd_handlers[]`, and lifecycle hooks in `cmd_earlies[]` /
  `cmd_prepares[]`. Query parsed command state with `fyai_cmd_state_is()`
  rather than copying it into configuration structs.
- **Separation of data and rendering:** Build the command result in `call->gb`
  and declare its presentation in `render` (`table`, `message`, `markdown`,
  `document`). Every verb automatically supports `--output json|yaml`
  (`tests/cases/output_formats.sh`). Backends return structured data and
  record diagnostics on error; they do not print outcomes. Only inherently
  presentational commands (history, stats, help, live UI, progress) write
  directly to the sink.
- **Streaming and async commands:** `mode: stream` emits chunks with
  `fyai_cmd_emit()`. `mode: async` returns `FYAI_CMD_PENDING`, populates
  `call->cancel` and `call->cleanup`, and completes via `fyai_cmd_done()`.
- **Flags and scopes:** Supported flags include `model` (sends a model
  request; only `model` verbs require provider credentials), `model-state`,
  `no-storage`, `storage-optional`, `transient`, and `interactive`.
  `while_busy`, `view`, `scope: view`, and `setting: {key}` are documented in
  `doc/command-schema-plan.md`. Mark session-mutable config keys with
  `x-fyai-scope: session`.
- **Completion:** `x-fyai-complete` must reference a kind registered in
  `complete_kinds[]` (`fyai_cmd_complete.c`); unit tests fail on unknown kinds
  or handlers. Cover new completion kinds in `tests/fyai_cmd_test.c` and
  `tests/cases/completion_bash.sh`.
- **Docs synchronization:** Every command and argument must have a
  description. Run `ninja docs-commands` after editing `data/commands.yaml`;
  the `commands_reference` test fails if `doc/commands.md` is stale.

## Model tools and events

Each model tool is declared in `data/tools.yaml` and backed by a
`struct fyai_tool_def` (`src/tools/fyai_tool_registry.h`) specifying its
executor, title row, result formatter, ordering class, and flags. Define the
registry entry in the `.c` file that implements the tool. Never branch on tool
name strings elsewhere; add a capability flag or field to `fyai_tool_def`
instead (`doc/tools-yaml.md`).

Events queued for the model use the canonical line format `[KIND 'NAME' TAIL]`
with an optional body. `fyai_event_pretty()` handles UI card rendering—never
alter the wire text delivered to the model to improve UI appearance.

## Skills

Skills are stored as branch state under the `skills` store key
(`doc/skills.md`). They enter the store exclusively via `skill import`,
`skill new`, or `skill edit`; never scan the filesystem for ambient skills.
`ctx->arena_skills` tracks `ctx->arena_config`. Validate all skill front matter
against `data/skill.schema.yaml`.

Forked skills (`context: fork`) expand into standard `agent` tool calls
through their registry entry's `expand` hook; do not introduce a parallel
sub-agent execution path. Enforce `ctx->tools_allow` in both
`make_tools_filtered()` and `fyai_execute_tool_call()`. Materialize skill
supporting files into a private `mkdtemp()` directory inside the executing
process (never pre-created by a parent for a child). Clean up with
`fyai_skill_dirs_release()`, and disown parent temp directories in
`fyai_ctx_fork_disown()`.

Skills of MCP servers live in `src/mcp/fyai_mcp_skills.c`
(`doc/mcp-skills-plan.md`). Never load one without the approval path of that
file, and never serve a file from the materialized directory: read and verify
it again. The `skills` store key also holds their approvals, under names with
`:`. Whether a call expands into another tool must not change while the calls
of one response run.
