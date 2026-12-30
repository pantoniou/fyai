# Plan: sub-agents send their UI model

Status: implemented. `doc/ui-model.md` describes the result; this plan stays
as the record of the reasons. Section 10 gives where the result differs.

A sub-agent with a display renders itself into a PTY, and each client replays
the bytes. This plan replaces the bytes with the UI model of the sub-agent.
Each client then renders a sub-agent with its own theme and width, as it
renders the main conversation.

## 1. The problem

One session can have more than one client: a driver and its watchers. Each
client has its own terminal. A driver on a light terminal and a watcher on a
dark one must both be legible at the same time.

The screen of a sub-agent takes this path now:

```
sub-agent                      worker                       each client
fyai_ui_open() on a PTY  -->   fyai_agent_pty_read()   -->  remote_ui_term_feed()
own theme, own width           fyai_terminal_tap():         replays the bytes in
writes SGR and cursor moves    a text of the work store     a fyai_terminal_view
```

The colours and the line breaks are fixed before the bytes reach a client. A
cell has the RGB value of a card, not the fact that it is a card. Text in the
default colour is the exception: each terminal resolves it. A dark card with
default text is thus not legible on a light terminal.

The worker has no terminal, so an `auto` theme resolves to dark in it, and its
sub-agents inherit that. To tell the worker the colours of one client does not
solve the problem: the other clients then get the wrong colours. There is no
correct value for the worker to have.

The same cause gives three more defects:

- A sub-agent has one width for all clients (`remote_ui_term_grant()` does
  nothing).
- A client that changes its theme or its colour scheme does not change a
  sub-agent that runs.
- A client that attaches from another terminal gets the colours of the first.

`doc/ui-model.md` has the rule that prevents this: the model holds no SGR, no
rendered rows, and nothing that depends on a width or a theme. The screen of a
sub-agent is an exception to that rule. This plan removes the exception.

## 2. Goals and limits

Goals:

- Each client renders each sub-agent with its own theme, width and settings.
- The worker and its sub-agents know nothing about a terminal of a client.
- The main conversation and a sub-agent use one renderer.
- A client can attach while a sub-agent runs, and gets its full state.

Not in this plan:

- Shells. A program in a terminal session writes terminal bytes, and a client
  must replay them. This includes a shell that a sub-agent starts.
- `/split` tiles that run fyai, such as `fleet pane`. They are programs in a
  terminal and take `FYAI_TERMINAL_VARIANT` from the worker. They probably
  have the same defect. Track it separately.
- The stored conversation. It is on the branch of the sub-agent already.
- `forwardSubagentText` and other frames for SDK clients.

## 3. What exists

| Part | State |
| ---- | ----- |
| UI model in the sub-agent | `fyai_setup()` makes one in each process. The producers write it. Nothing reads it in a sub-agent. |
| Encoder of a model | `sdk_model_store()`, `sdk_model_text()` and `sdk_model_start()` in `fyai_claude_sdk.c`: a snapshot, then each change. |
| Mirror of a model | `fyai_uimodel_mirror_store()` and `fyai_uimodel_mirror_text()`. |
| Renderer | `fyai_uidraw.c`. Its state is in `ctx->uistores`, so a second context can have a second renderer. |
| Bands with no display | A worker has them while `fyai_uimodel_consumed()` is true. |
| Second context for a render | `fyai_uimodel_view_detach()`, as the branch browser uses it. It has no model now. |
| Channel | JSON-RPC between the sub-agent and its parent. `agent/event` carries the state, `agent/control` carries `input`, `subscribe` and `cancel`. Both travel through nested agents. |
| Markdown of a sub-agent | `agents_publish()` sends the tail of the live document as `source` to an attached view. It sends the whole tail each time. |

The last row shows that the idea works. This plan makes it complete and
replaces it.

## 4. Design

```
sub-agent                     worker                        each client
producers write the     -->   one mirror for each     -->   one mirror for each
UI model; no display          agent; relays frames          agent; renders it
      ui/store, ui/text       {..., agent: ID}              with its own theme
```

### 4.1 The stream

The sub-agent sends the notification `agent/ui {execution, frame}` on its
JSON-RPC channel. The frame is a `store` or `text` frame, as a worker sends:

- `{subtype: store, store, seq, root}` replaces the root of a store.
- `{subtype: text, id, offset, data}` appends to a text. `closed: true` ends
  it.

The parent starts the stream with the control `ui`. The answer is a snapshot: each
open text, then each store. A change after it is a delta. The parent
subscribes while a consumer reads its own model, so a run with no client sends
nothing.

The encoder and the mirror move from `fyai_claude_sdk.c` to a shared file,
`src/front/fyai_uistream.[ch]`. The worker uses the same code for its clients
and for its sub-agents.

### 4.2 The names

A text id is unique in one process only. Each agent thus has a name space. The
key is the execution id, which the root process gives.

- The parent sets the execution of a frame from the connection that it came
  on. It accepts another execution only for an agent that was admitted through
  that connection. A sub-agent cannot write the model of another agent or of
  its parent.
- A frame to a client has the member `agent: ID`. A frame without it is the
  model of the session.

### 4.3 The stores

| Store | From a sub-agent |
| ----- | ---------------- |
| `transcript` | yes: the live document, and the task in the member `task` for its card |
| `work` | yes: tool bands, shells, and the progress of its own sub-agents |
| `panels` | yes: its todo list |
| `log` | yes: notices and diagnostics |
| `session` | only the state of the turn; the title comes from the worker |
| `questions` | no: a question goes through the ask request, as now |
| `state` | no: a client uses its own display configuration |

The parent drops a store that is not in this list.

A sub-agent gets `fyai_uimodel_consumed()` true. The tool list reads that
value to offer `ask_user`. Check that a sub-agent gets the same tools as
before.

### 4.4 The worker

The worker keeps one mirror for each sub-agent that runs, to give a snapshot to
a client that attaches. It does not render. `items` of the `work` store has
`model: ID` in place of `terminal: {source, rows, cols}` for an agent.

A sub-agent that ended keeps its mirror while its item is in the store. A
client can then draw the last state. The worker sends the end of the item after
the last frame of the agent.

`fyai_uimodel` functions take a context. A mirror is a view context
(`src/front/fyai_uiview.c`) with a model of its own, so the worker holds one
view with drawing off for each sub-agent.

### 4.5 The client

The client makes a view context for each agent: a copy of its context with its
own `uistores`, sink and `render_width`. It borrows the palette, so a theme
change reaches it. The mirror of the agent is the model of that context, and
`fyai_uidraw_store()` draws it.

The output is SGR rows. The tile and the inline block take these rows. The
title, the state mark, scroll, zoom and selection stay the work of the client,
as they are now.

A change of width or theme renders the agent again from its source. A stream
renders at the interval of the live document and draws only the rows that the
tile shows.

Two parts of the renderer assume one display in a process. Step 1 must prove
that they can be separated:

- The terminal sink draws a live document and bands through `ctx->screen->ui`.
  `fyai_sink_create_render()` writes to a file, and must be checked for a live
  document, for bands and for a repeated render.
- `fyai_uidraw.c` tests `fyai_uimodel_mirrored()` for echo and stored turns.
  An agent has neither.

If the terminal sink cannot do this, add a sink backend that renders to rows.
Do not add a second renderer of documents.

### 4.6 Input and focus

The prompt of a focused agent is view state, so it moves to the client:

| Now | After |
| --- | ----- |
| `agent/focus` tells the agent to draw its prompt | The client draws the prompt. `agent/focus` goes. |
| Keys go to the PTY of the agent | The client sends a line: `fyai_agent_input {agent, text}`. The worker uses the control `input`. |
| Escape and Ctrl-C go to the PTY | `fyai_agent_interrupt {agent}`. The control must stop the turn and not the agent, as Escape does now. |
| Keys to a shell in an agent go through the PTY | `fyai_terminal_input` with `agent: ID`. The parent passes it to the session of the agent. |

A watcher cannot send these requests.

### 4.7 The wait for input

`fyai_agent_wait_poll()` looks for a process that reads the terminal, and takes
the last line of the screen as the prompt. With no PTY there is no such
process. The sub-agent knows its own state, so it reports it: `agent/event` gets
`waiting: {reason, text}` for an open question or for a shell of its own that
waits. The parent makes the same report to the model from it.

The model tool `agent_input` types on the terminal of a sub-agent. It becomes a
line for the sub-agent, or keys for the shell that waits. The raw form
(`enter: false`) has a meaning for a shell only. Update `data/tools.yaml`.

### 4.8 Nested agents

A direct child has a full display, and a grandchild has compact progress. This
does not change. The progress of a grandchild is a band in the `work` store of
the child, so it needs no new code.

An attached view of a nested agent uses `subscribe` for that execution. Each
parent on the route passes the frames on. `source` of `agent/event` and
`AGENT_SOURCE_MAX` go.

### 4.9 Load

- A root that a newer root replaces before it is sent is dropped. Texts are
  sent once and in order.
- A client that is slow gets the flow control of
  `doc/remote-sessions-sdd.md`, section 5.3. It asks for a new snapshot of the
  agent.
- The worker must not block on a client, and a sub-agent must not block on the
  worker. Check what a full pipe does to `fyrpc_notify()`.
- The live document of an agent stays open for its complete run, so the text
  can become large. Measure ten agents in parallel with two clients before a
  bound is selected.

### 4.10 Painted bands

A band of the format `rows` holds a body that its producer painted. A worker
paints it with the theme of the worker, so it can have this defect in the main
conversation too. Step 3 checks each caller of `fyai_sink_band_paint()` that
gives a body: `fyai_stream.c`, `fyai_cmd_fsview.c`, `fyai_tools.c` and
`fyai_agents.c`. A body with colour becomes `markdown`, `code` or `tool-view`.
The parts of the log store that hold text in its final form get the same check.

## 5. What goes

- The commits `c52b26940` and `68b5695c5`, and the uncommitted `terminal`
  record: `client_variant`, `terminal_depth`,
  `fyai_markdown_terminal_record()`, `fyai_markdown_terminal_adopt()` and
  `fyai_client_terminal`. None of them is pushed.
- `theme_variant` in the spawn state.
- `cfg->agent_pty`, `agent --pty`, `cfg->agent_focused`, and the PTY of
  `fyai_tool_job_spawn()` for an agent.
- The terminal parts of `fyai_agent_view.c`, and the agent parts of
  `struct remote_ui_term`.
- The local display of an agent in the process that runs it. Split mode is the
  only interactive mode, so only a client should open a UI. Confirm this
  before the removal.

No compatibility is kept. A client and a worker of different versions are not
supported.

## 6. Steps

Each step builds and passes the tests. The PTY stays until step 7, so an agent
always has a display.

0. **Remove the terminal record.** Take out what section 5 lists first. The
   defect is then as it was before this work, until step 5.
1. **Prove the renderer.** Render a recorded model of an agent to rows in a
   second context, at two widths and two themes, in a unit test. This step
   decides the sink question of section 4.5. If it fails, stop and change the
   plan.
2. **Share the stream.** Move the encoder and the apply side of the mirror to
   `fyai_uistream.[ch]`. The worker uses them. No behaviour changes.
3. **Send from the sub-agent.** Add `agent/ui` and the snapshot. Do
   the check of section 4.10. A forked sub-agent drops the model of its parent
   with `fyai_uimodel_abandon()`, so it must make a new one.
4. **Relay in the worker.** Add the mirrors, the checks of section 4.2, and the
   `agent` member of the frames.
5. **Draw in the client.** Draw tiles and inline blocks from the mirror. The
   defect is corrected here.
6. **Move the input.** Do sections 4.6 and 4.7, `/btw` and the attached view.
7. **Remove the PTY** and the rest of section 5.
8. **Documents.** Update `ui-model.md`, `ui-architecture.md`,
   `terminal-ui-rules.md`, `agent-protocol.md`, `agent-fork-model.md`,
   `remote-sessions-sdd.md`, `source-layout.md` and
   `rules/runtime-and-agents.md`.

## 7. Tests

The test that was missing comes with step 5. It attaches a driver on a light
terminal and a watcher on a dark one to the same session, starts one sub-agent,
and reads both screens. The card of the task must be the card of the prompt on
each screen. A test with one client cannot find this defect.

| Test | Checks |
| ---- | ------ |
| Two clients, two themes | Each screen has its own colours at the same time |
| Two clients, two widths | Each screen wraps at its own width |
| Scheme change while an agent runs | That client changes, the other does not |
| Attach while an agent runs | The snapshot gives the full state |
| Worker restart and reconnect | No agent is drawn twice, none is lost |
| Agent killed in a write | The tile ends with a failure |
| Ten agents in parallel | Order, and the measurement of section 4.9 |
| A frame with a false execution | The parent drops it |
| `agent/spawn: fork` and `exec` | The same display |
| An agent in a view | The stream crosses the sandbox |
| A shell in an agent | Its screen, its keys and its wait for input |
| No client | The sub-agent sends no stream |

The present `ui_agent*`, `ui_inline_tool_agent`, `ui_btw_*` and `remote_agent`
cases stay. A case that checks the PTY itself changes with step 7. Run the full
ASAN suite after steps 2 to 7.

## 8. Risks

| Risk | Answer |
| ---- | ------ |
| The sink cannot draw two live documents in one process | Step 1 finds this before other work starts |
| Each client renders each agent, which costs more than a replay | Draw visible rows only; measure in step 5 |
| The keys of a shell in an agent get worse | Step 6 has a test for it before the PTY goes |
| An agent shows less than now, such as a status that only its own UI draws | Compare the screens of steps 4 and 5 for each `ui_agent*` case |
| The model of an agent has data that a client must not see | It holds what its screen shows now; the list of section 4.3 is the limit |

## 9. Decisions to make

1. **The defect until step 5.** Either leave it, or give text on a card an
   explicit colour now. The second makes each card legible on each terminal,
   but the card does not match the theme. Recommended: leave it if the work
   starts now.
2. **Raw keys to an agent.** Recommended: remove them, and keep raw keys for
   shells.
3. **The height of a tile.** An agent has the fixed height of its PTY now.
   Recommended: keep the same setting, `display/inline_terminal_rows`, and let
   the client scroll.

## 10. Differences in the result

- The sub-agent sends `agent/ui {execution, frame}`, and the parent asks for it
  in the answer to the admission.
- The worker keeps a journal of the frames of each agent, so that a late client
  and a new theme or width get the earlier work too.
- A shell of a direct sub-agent is a block or a tile of its own, not rows of
  the agent.
- No report says that a sub-agent waits for input: its own shells are answered
  by its model, and a question goes through the ask request.
- The attached view still shows the Markdown of `agent/event`, which the client
  renders.
- The load of ten agents in parallel is not measured, and no test sends a frame
  with a false execution.
