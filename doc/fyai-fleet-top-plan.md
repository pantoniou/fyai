# Plan: `fyai fleet top`, automatic panes, Rex integration

Source: `fyai-rex-integration.md` (proposal, 12 Dec 2026), `doc/fyai-fleet-sdd.md`.

## Status

Done: question identity in `fleet list` and the supervisor state, `session
answer --request`, `fleet pane` (full, compact, question), `fleet top` with the
`rex`, `tiles` and `none` hosts and the pane policy (`fleet/top/*`). Tests:
`fleet_supervise`, `fleet_pane`, `fleet_top` (a fake `rex` on PATH),
`fleet_top_tiles`.

Then step 3:
- `generation` per worker start, in the live rows and in `fleet list`;
- server subscriptions (`fyai_fleet_subscribe`, `fleet_sessions` frames);
- `fleet watch` (`src/remote/fyai_fleet_stream.c`), tested in `fleet_stream`;
- `fleet top` follows the stream on the event loop instead of polling.

The fleet SDD covers this in section 11.3. Step 4, `contrib/rex/`, has the
actions `fyai_top` and `fyai_next_question`, the scripts `fleet-window.lua`
and `fleet-label.lua`, and a README.

Not done yet: a run against a real Rex. The Lua was checked only for syntax
and against a stub of `rex`. The question pane still polls once a second.

## Goal

One supervisor action – go to the next member that needs a decision – with an
overview of the whole fleet and panes that open and close on their own. Panes
live in fyai's own work-pane tiles or in Rex blocks, behind one interface.

## Key idea: a pane is a command

Every pane, whatever hosts it, runs one command:

```sh
fyai fleet pane NAME --view full|compact|question
```

- `full` – `fleet attach NAME`: driver if the member has none, watcher otherwise.
- `compact` – a streaming read-only view of the member's transcript (the watcher
  frame stream, rendered small), with one input line that goes out as
  `session send`. No driver role is taken.
- `question` – only the pending question card; picking an option goes out as
  `session answer` (with `--request` once step 2 lands). Shows "no open
  question" otherwise.

A pane host then only has to open, close, focus and list terminals running
that command:

| Host | Open | Focus | Identity |
|---|---|---|---|
| `tiles` | work-pane tile running the command, as `/jump --split` does | tile focus | tile id |
| `rex` | `rex run --split=… --focus=false --label … --json -- fyai fleet pane …` | Rex block focus | block id from `--json` |

`fleet top` keeps a map `(root, project, branch, generation) → (host, pane id,
view)` and checks it again after reconnects; a pane whose member changed
generation or was deleted is closed or relabelled.

## Step 1 – `fleet top` v0 and automatic panes (first)

Data, no server changes:

- the per-member supervisor connections of `fyai_fleet_watch` (the root Fleet
  panel already uses them) for live state and last reply;
- `fleet list` polls for stored and lost members and for the driver role.

Overview:

- one row per member: state glyph, `PROJECT:BRANCH`, title/task, time in state,
  driver/watcher/none, last reply;
- keys: next waiting member, next failure, attach (`full` pane), pin/unpin,
  change a pane's view, filter (project, state), back to overview;
- opening the overview never starts or resumes a member; attach to a stored or
  lost member asks first.

Layout policy (`fleet/top/...` configuration):

- candidates in order: pinned, waiting (oldest first), crashed/error, running;
- at most `fleet/top/max_panes` panes; the default view for each class
  (waiting → `question`, running → `compact`, pinned → its chosen view);
- a pane closes when its member leaves its class and is not pinned, after a
  short hold so it does not flicker;
- never moves focus by itself: a new waiting member raises an indicator; the
  "next" key moves focus.

Work items:

1. `fleet pane` command with the three views (`full` reuses `fleet attach`).
2. Compact view: render watcher frames in a small terminal (the deferred
   "streaming member tiles" of fleet SDD milestone 7).
3. Pane host interface; `tiles` host on the existing work-pane tiles.
4. `rex` host: shell out to `rex run --json`, `rex` focus/close; detected when
   running inside Rex, chosen with `fleet/top/host` (`auto|tiles|rex`).
5. `fleet top` page: overview rows, keys, layout policy, pane map.

Tests: mock-provider fleet with live, stored and lost members – no worker
starts on open; waiting member gets a `question` pane; answer closes it;
pinned pane survives; pane cap holds; same branch name in two projects maps
to two panes. The `rex` host is tested against a fake `rex` script on PATH
that logs its arguments and returns JSON block ids.

## Step 2 – Question identity

- Worker reports `{request_id, summary, opened_at}` with its waiting flag; the
  server keeps it per session.
- `fyai_session_state` carries `question`, `generation` (per-server counter on
  each worker start) and `since` – making fleet SDD section 7 true.
- `fleet list` rows gain `generation`, `role`, `question`, `updated_at`;
  `--waiting` filter.
- `session answer --request ID`: rejected if that question is no longer open.
- `fleet top` switches from the waiting flag to request ids: one queue item per
  question, cleared everywhere when anyone answers.

## Step 3 – `fleet watch --output json`

- One subscription per server covering every session under it, events with
  `(server_epoch, seq)`; resnapshot on gap or reconnect.
- Events: `state`, `question.opened`, `question.closed`, `member.added`,
  `member.removed`.
- `fleet top` moves from per-member connections and polling to this stream.

## Step 4 – `contrib/rex/`

- Lua: a keybinding for "next question" that forwards to `fleet top`, an
  example layout that starts `fleet top --host rex` in the supervisor block,
  install notes.
- Manual run of the proposal's acceptance table on a real Rex.

## Out of scope

Remote hosts (fleet SDD open question 1); web front end.

## Open questions

- Compact view: render the full page in a small tile, or a dedicated
  transcript-only layout?
- Should `question` panes allow free-form answers, or options only?
- Does the `rex` host need Rex events (block closed by the user) in v0, or is
  checking with `rex` on each refresh enough?
