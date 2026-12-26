# Event sources

## Status

Design, in part implemented. It builds on `doc/events.md` and closes its
gaps "Structured events" and "Other event sources".

**The wire.** `doc/mcp-modern-plan.md` is the authority for the wire. A
source is an MCP server with the standard Events extension
`io.modelcontextprotocol/events` (SEP-3415) on MCP 2026-07-28.

Implemented:

- The wire of the extension for stdio servers and for servers over HTTP
  (the GET stream of server-sent events, opened again with
  `Last-Event-ID`): handshake, kinds, events, rejections, acknowledgement
  on publish, credits (`mcp/servers/NAME/events`).
- Restart of a configured stdio source that goes down, with backoff.
- `list` and `wait` on sources, the live panel line.
- `fyai source lines`, and line sources in the configuration
  (`lines: COMMAND`).
- `source_start`: the model starts a source.
- Bound actions, trust levels, route rules that drop or wake.
- The decision primitives: `tool_choice`, `fyai decide`, personas with a
  result schema, canned deciders, route `decide:` steps,
  `fyai source decide`, deciders on decision models (System One API, and
  decision models of OpenRouter) with a fallback to a chat model, with
  scores and images, chains of deciders with tool steps, and the `decide`
  tool.
- For conversations: an idle session follows its branch (step 1 of
  "Conversations and active branches").
- Conversations in the project server: the route `do: {wake:
  branch-per-conversation, from: BRANCH}` gives each conversation a branch
  that the source names and a member of the project server; the session that
  runs the source (the owner, such as the root session of `fyai -b BRANCH
  serve`) keeps the source, and members answer through the server and the
  owner ("Conversations in the project server, as built"). Line sources name
  conversations too, and `/event` makes an event by hand, of an MCP source or
  of a built-in one (`fleet`, `agents`, `monitor`); `/mcp event` is its
  deprecated alias.

The rest is design; "Work, in order" says what is left.

## Problem

Take a Slack bridge built on what fyai offers today, the obvious way:

1. A Socket Mode bot, started by hand, appends each accepted message to a
   journal file, `inbox.jsonl`.
2. A `monitor` runs a watcher script, a polling `tail` that keeps its
   position in an offset file and prints a "bridge down" line when `pgrep`
   finds no bot.
3. The model reads the line, does the work, and runs a reply script
   from the shell with the right `channel` and `ts`.

The weak points:

| Weak point | Cause |
|---|---|
| The model must restart the monitor every 30 minutes | A monitor lives for one tool call, with a time limit. |
| 200 events and the monitor stops | The firehose cap protects against a chatty command, not a real feed. |
| Lost or repeated messages | The offset is saved when a line is printed, not when the turn that holds it is stored. |
| Liveness by `pgrep` and a poll every second | fyai does not own the bot process. |
| Untyped events | A line of text. Nothing checks it. The model parses JSON out of `[monitor 'slack'] ...`. |
| Replies through the shell | The model must pass the right message id (`ts`, not `thread_ts`) and load the token file each time; a wrong id replies into the wrong place. |
| Trust lives in the bot | `SLACK_ALLOWED_USERS` is the only gate. fyai does not know who sent an event. |
| Every event costs a turn of the main model | Nothing cheaper looks at an event first. |

## Goal

A program that fyai starts, or a socket it connects to, speaks JSON-RPC 2.0.
In the handshake it declares the kinds of events it sends, each with a JSON
Schema, and the actions that answer them. fyai owns the process, validates
each event, stores it as a typed record, acknowledges it when it is safe, and
routes it: to rules, to a small decision model, or to the agent.

## Choice: an MCP extension, not a new protocol

A source is an MCP server that offers the standard Events extension,
`io.modelcontextprotocol/events` (SEP-3415, Beta), on MCP revision
2026-07-28. The extension needs that revision. The kind fields that only fyai
uses (principal, conversation, actions, render, and so on) travel in
`_meta["io.github.pantoniou.fyai/kind"]` of each event type, and the
configuration `mcp/servers/NAME/events/kinds/TYPE` adds or overrides them, so
a third-party server needs no fyai field.

Reasons:

- The MCP client already spawns, sandboxes, restarts and tears down stdio
  servers, speaks HTTP, and does OAuth (`lib/libfymcp/fyai_mcp.c`).
- A source needs actions (post a reply, add a reaction). Those are MCP tools.
  One process, one config entry, one handshake.
- The extension is standard. A source written for fyai works in other
  clients (Claude Code has a client behind a flag), and fyai can use sources
  written for them. A client that does not offer the extension gets the
  tools and no events.

The wire is newline-framed JSON on stdio, as MCP stdio is. A program that is
not an MCP server is wrapped by a line source (see "Line sources").

A standalone protocol would duplicate spawn, sandbox, auth and tool plumbing
for no gain in expressiveness. fyai adds no method of its own: only `_meta`
keys under `io.github.pantoniou.fyai/`.

Only the wire is the extension. Routing, trust, decisions, compaction and
archives are policy of the client, held in fyai's config and applied to the
stored records. A source knows nothing of them.

Claude Code channels (`experimental["claude/channel"]`) are accepted too,
through an adapter: a legacy-era server with that capability is a source with
one event type, `channel` (plan §10).

### Why not resource subscriptions

MCP has `resources/subscribe` and `notifications/resources/updated`. The
notification carries no data, only a URI, so each event costs a
`resources/read` round trip. It has no event identity, no cursor and no
schema. The Events extension has them.

## Negotiation

There is no handshake in 2026-07-28 (plan §4.1, §9.1). For a server entry
with `events` on, fyai puts `"io.modelcontextprotocol/events": {}` in
`extensions` of the client capabilities that every request carries in
`_meta`. The server is a source when its `server/discover` result has
`capabilities.extensions["io.modelcontextprotocol/events"]`; with
`listChanged: true` its list of event types can change. Otherwise the server
is a tool server only, fyai warns "NAME offers no events", and it sends no
`events/*` request to it. A legacy-era server gets the same warning, unless
it is a channel.

## Event types

fyai lists the event types with `events/list`, paginated with `cursor` and
`nextCursor` (plan §9.2). One entry:

```json
{"name": "message",
 "description": "A Slack message addressed to the bot",
 "delivery": ["push", "poll"],
 "inputSchema": {"type": "object", "properties": {}},
 "payloadSchema": {"type": "object", "required": ["user", "channel", "ts", "text"],
   "properties": {"user": {"type": "string"}, "channel": {"type": "string"},
                  "ts": {"type": "string"}, "thread_ts": {"type": "string"},
                  "text": {"type": "string", "maxLength": 40000}}},
 "_meta": {"io.github.pantoniou.fyai/kind": {
   "principal": "/user",
   "conversation": ["/channel", "/thread_ts"],
   "actions": {"reply": {"bind": {"channel": "/channel", "thread_ts": "/ts"}},
               "react": {"bind": {"channel": "/channel", "ts": "/ts"}}}}}}
```

An event type is a kind of the event core. Its `name` follows the rule of a
kind name and may also contain `.` (`email.received`). fyai receives
`notifications/events/list_changed` on its `subscriptions/listen` stream
(`eventsListChanged: true`), lists again, stops the subscriptions whose type
went, and starts the ones that the configuration now selects.

Per kind. `payloadSchema`, `inputSchema` and `delivery` come from the event
type. The other keys come from `_meta["io.github.pantoniou.fyai/kind"]`,
merged with `mcp/servers/NAME/events/kinds/TYPE`; the configuration wins, key
by key.

| Key | Meaning |
|---|---|
| `payloadSchema` | JSON Schema of `data`. Checked with `fyai_schema_validate()`. Absent is `true`. |
| `inputSchema` | JSON Schema of the arguments of a subscription. |
| `delivery` | The delivery modes the type offers: `push`, `poll` (and `webhook`, which fyai does not use). |
| `principal` | JSON Pointer to who caused the event. Config maps it to a trust level. |
| `conversation` | Pointers whose values together name the conversation the event belongs to. Used for routing and for threads. |
| `render` | How the transcript draws the data of the event: see "How the user sees an event". |
| `durable` | Whether the event is committed to the inbox on accept; see "Conversations". Built-in kinds only. |
| `stale` | Seconds after which an event that waited says so to the model, `(received 3 h ago)`. Overrides `events.stale` (default 60); 0 never says it. |
| `max_age` | Seconds after which an event that waited is not delivered. Overrides `events.max_age` (default none). A source with the delivery extension is told `dropped` with `reason: expired`. |
| `actions` | Tools of this server that answer this kind, with arguments bound from the event. |

A kind schema is a contract. fyai rejects a server whose schema uses a keyword
the validator does not support, when it lists the types, not at the first event.

**Order across types** (plan §9.9). Only the events of one subscription
keep their order on every transport. Events of different types can change
order over HTTP, in `poll` delivery, when one subscription falls behind,
and at a replay. So events that depend on each other (a message, its
edits, its reactions) go in one type with a discriminator field, such as
`slack.event` with `type: message|edit|reaction`. fyai also sorts the
events of one source that go into one turn by `timestamp`, then by arrival.

## Subscriptions

A subscription is one pair of event type and arguments (plan §9.3). Its key
is the type name when the arguments are `{}`, else the name, `#`, and the
first 12 hex digits of SHA-256 of the canonical JSON of the arguments.

- `events: true` subscribes with `arguments: {}` to each type whose
  `inputSchema` accepts `{}`. Other types are listed and not subscribed.
- `events: {subscribe: [{name, arguments}]}` subscribes to exactly these.
- `events/delivery` is `auto` (push if the type offers it, else poll),
  `push` or `poll`.

## Events

**Push** (plan §9.4). fyai sends one long-lived request per subscription:
`events/stream {name, arguments, cursor, maxAgeMs?, heartbeatMs}`. `cursor`
is the stored cursor of the subscription key, or `null` on the first start.
The server answers with notifications that carry
`_meta["io.modelcontextprotocol/subscriptionId"]`, the id of the request:

| Notification | fyai |
|---|---|
| `notifications/events/active {cursor, truncated, heartbeatMs}` | The subscription is live. `truncated: true` warns that events were lost. |
| `notifications/events/event` | The event, below. |
| `notifications/events/heartbeat {cursor}` | Restarts the silence timer; with no event in flight the cursor is kept for the next publish. |
| `notifications/events/error` | A warning; the stream stays. |
| `notifications/events/terminated` | The stream ended; fyai sends it again after the stream backoff. |

An event:

```json
{"method": "notifications/events/event", "params": {
  "eventId": "C0123ABCD/1700000000.000100",
  "name": "message",
  "timestamp": "2026-01-01T00:00:00Z",
  "data": {"user": "U0OWNER", "channel": "C0123ABCD", "ts": "...", "text": "..."},
  "cursor": "1700000000.000100",
  "_meta": {"io.modelcontextprotocol/subscriptionId": 7}}}
```

- `eventId` is the core `id`, with the same rules. It is unique within the
  source. fyai drops an id it already stored, so a resend after a crash is
  harmless.
- `name` is the kind. `timestamp` is the record `time`; `stale` and
  `max_age` count from it, capped at the receive time.
- `cursor` is opaque to fyai. It is stored and given back.
- `_meta["io.github.pantoniou.fyai/decision"]` is the decision of
  `fyai source decide`.
- An event that fails its schema is not delivered. fyai counts it
  `rejected` and shows a diagnostic. A source with the delivery extension
  gets the outcome `rejected` with the problems.

Over HTTP, an `events/stream` is a POST whose answer is a stream of
server-sent events, read as the messages come (plan §7.1). There is no GET
stream, no session id and no `Last-Event-ID`: a stream that breaks is sent
again with the stored cursor.

**Poll** (plan §9.5). `events/poll {name, arguments, cursor, maxEvents}`
returns `{events, cursor, truncated, hasMore, nextPollMs}`. The next poll is
at `nextPollMs`, clamped to 1 s to 5 min, or at once when `hasMore` is true.

## Cursor and flow control

The Events extension has no ack. fyai stores the cursor of each subscription key
in the branch store when the turn that holds the event is published
(`doc/event-durability-sdd.md`, section 3.3; plan §9.6), and gives it back in
the next `events/stream` or `events/poll`. A crash before the publish makes
the source send the event again from the stored cursor; the id makes the
resend harmless. Delivery is at least once, and the record is stored once.

A window replaces credits: `events/window` (default 16) bounds the events of
a subscription that are received and not yet published. When a push
subscription reaches it, fyai cancels the stream and sends it again with the
stored cursor once the window is half empty; the id ring drops what it has.
A poll asks for at most the room of the window and is not sent while the
window is full. `/source pause NAME` cancels the streams or stops the poll
timer; `resume` starts them again.

**The delivery extension** (plan §9.10). A source that declares
`io.github.pantoniou.fyai/delivery` gets back the outcome of each event:
the notification `notifications/io.github.pantoniou.fyai/outcome` with
`published` (with the stored `cursor` and the conversation `branch`),
`answered`, `dropped` (`reason`: `route`, `decider`, `expired`), `rejected`
(with `problems`) or `duplicate`. Such a source keeps an event until its
terminal outcome, so it is kept until fyai stored it. With `credits: true`
it also paces itself with credits, and the window causes no replay. Our
own sources declare it; a standard server never sees it.

## Health

The heartbeat is the health (plan §9.4). fyai asks for `heartbeatMs`
(`events/heartbeat`, default 30 s) in `events/stream`, and the server sends
`notifications/events/heartbeat` while it is healthy: a Slack source sends it
while its socket to Slack is up. No message for 3 × `heartbeatMs` puts the
subscription down. A source over stdio is restarted with backoff; over HTTP
or a tunnel the stream is sent again. This replaces `ping`, `pgrep` and
`{"bridge":"DOWN"}`.

**Restart, as built.** A configured source over stdio whose connection
closes (its process ended, or it broke the protocol) starts again: after
500 ms, a wait that doubles up to 30 s, and starts at 500 ms again once
the source stayed up 30 s. The session warns that it went down and says
when it is up again; `list` and the live panel show it `restarting`. A
`wait` on it keeps waiting. The new process goes through the handshake
with the cursor that fyai acknowledged last, so it resends what was not
taken; the ids that fyai saw drop a resend of what was. Events waiting
for a decision are dropped, as the source sends them again. Its tools go
until it is up, then come back. A source that `source_start` started is
not restarted, nor is a source over HTTP, whose stream opens again by
itself. `ping` on an interval is not built; the heartbeat of plan step 9
takes its place.

## Lifetime

A configured source belongs to the session, as an MCP server does: it starts
in `STARTING`, lives across exchanges, and stops in `STOPPING`. It has no
time limit. `/clear` and `/reset` do not stop it; they drop undelivered
records of the old conversation and keep the cursor where it was published.

A source can also be started by the model with a tool, for an ad-hoc feed:

```text
source_start {name, command, workdir}
```

It lives for the session, as a terminal session does, and `cancel` stops it.

**As built.** `source_start {name, command, workdir}` runs `/bin/sh -c
COMMAND` as a stdio MCP server with `events: true`, in a session with or
without configured servers.

- Its command comes from the model, so it runs under the tool sandbox of
  the shell commands (`fyai_tools_confine` in the child), not unconfined as
  a configured server does. It pins the scope of the exchange while it
  lives, so `sandbox_scope: exchange` does not end it.
- Its bound actions become tools when it is up: the tools are published
  and the request state rebuilt when its startup settles.
- `list` with kind `sources` marks it `by: model`. `cancel` (kind `source`)
  stops it: what waits on its connection fails
  (`jsonrpc_conn_shutdown`), its events waiting for a decision are
  dropped (the source sends them again if it restarts), its process group
  gets the stop ladder, and its tools go. The entry stays, out of every
  lookup, until the session ends, so a later `source_start` can take the
  name. `cancel` does not stop a configured source.
- It is not offered to a sub-agent. A source that dies is shown `down`;
  nothing restarts it.

When no session runs, nobody consumes. The source keeps its backlog, and the
next session resumes from the stored cursor. Hosting sources in the fleet or
`serve` process, with a durable branch inbox, is the later step described in
`doc/events.md` "Durable events".

## Records

An event becomes a record, not a line of text:

```yaml
event:
  source: slack
  kind: message
  id: C0123ABCD/1700000000.000100
  time: 2026-01-01T00:00:00Z
  principal: {id: U0OWNER, trust: owner}
  conversation: [C0123ABCD, 1700000000.000100]
  data: {...}
```

The live queue of `fyai_event_inject()` carries the record. The existing
text events (`wait`, `agent`, `monitor`) become records of the built-in
source `fyai` with a string `data`, so a waiter, a card and a stored turn
treat all events the same.

What the model sees: one user message that frames the data as external,

```text
[event slack/message from U0OWNER (owner)]
<external-data source="slack" kind="message" id="...">
{"channel": "C0123ABCD", "ts": "...", "text": "..."}
</external-data>
Answer with: slack_reply, slack_react (the thread is already bound).
```

Events that arrive during a turn are delivered together at the next model
request, as now.

### How the user sees an event

The text above is for the model; the transcript draws the same event for the
user, and only draws: nothing here changes what the model reads. The card has
a header (`event`, source and kind, id, the principal and its trust), then
the data as YAML, one key to a row, and a long string folded to the card (at
80 columns, or 132 when the card holds them) with its value unchanged. A
string with line breaks is a YAML block. The YAML stands in a block with no
language, so it has no label. Data that is a string, a number or a boolean,
and no mapping or list, reads as text. Data that is no JSON is shown as it
came. The transcript that is drawn again when a session ends or is read later
shows the same rows as the live draw, for a result of an MCP tool too. Without Markdown the transcript shows the text of the event as it was.

A kind can say how its data reads best with `render`, next to its schema:

```json
"render": {"title": "{user} in {channel}", "text": "text", "wrap": true,
           "hide": ["ts"]}
```

| Key | Meaning |
|---|---|
| `title` | A line over the data. `{field}` is the value of a field of the data (a string, an integer or a boolean). At most 160 bytes, one line, and no Markdown of its own. |
| `text` | A string field drawn as a block of its own, with its line breaks, and broken between words at the card width when `wrap` is true (the default). |
| `hide` | Up to 16 fields that are not drawn; `text` is not drawn twice. |

The rest of the fields are drawn as YAML. A template of another shape is none:
the data is drawn as YAML without it.

The template travels with the record. The frame of the event carries it as an
attribute, `render='{...}'`, in the same JSON as above, with `'`, `<`, `>` and
`&` written as `\uXXXX` so that nothing of it can leave the tag, and at most
512 bytes (a longer template is left out). A transcript read after a restart,
or on another branch while the source does not run, draws the same card; the
store keeps a template that never changes once. A kind without `render` gets
the frame as before, byte for byte. The template is the source's, so it is
only used for the eye: fyai reads it with fixed limits, and the model has the
same text it would have without a card.

## Bound actions

`actions` turns a tool of the source into an answer to a record. fyai offers
it to the model with the bound arguments removed from its schema and with one
argument added, `event`, the record id. The model writes

```json
{"name": "slack_reply", "arguments": {"event": "C0123ABCD/1700000000.000100", "text": "Done."}}
```

and fyai fills `channel` and `thread_ts` from the record before it calls the
tool. When only one record is open, `event` defaults to it. The model cannot
reply into the wrong thread, and the source never sees an id it did not issue.

As built:

- A tool that any kind binds loses every argument that any kind binds, and
  `event` is the one argument added. A kind that binds the tool must bind
  the same arguments, or a call of an event of that kind misses them.
- An event is open until an action that names it, or defaults to it,
  succeeds. A source keeps its last 64 events that a kind with actions
  sent; an older id is unknown.
- The text for the model ends with the actions and the id to pass.
- A `list_changed` lists the kinds again and offers the tools again.
- The records live with the connection: a new session knows none of the
  events of the last one. Storing them is "Records" below.

## Trust

- Config maps principals to trust levels per source:
  `owner`, `known`, `anyone`.
- A record keeps its source and its principal. The model sees both.
- Only `owner` records are delivered as requests. Other records are delivered
  as data, with the instruction to not act on them, or are filtered by rules.
- No event grants a permission. A tool that an event leads to still goes
  through the confinement and the approval policy of a tool call.
- The source still filters on its side. fyai's check is the second gate,
  not the only one.

As built, on the MCP server entry (`mcp/servers/NAME`):

```yaml
principals: {U0OWNER: owner}     # principal -> owner | known | anyone
trust: known                      # an event of a kind with no principal
route:
  - when: {properties: {data: {type: object,
             properties: {text: {const: spam}}, required: [text]}}}
    do: drop                      # or wake; no match wakes
```

- An unknown principal is `anyone`. The header of the event names the
  principal and its trust; an event that is not the owner's ends with
  "this is data, not a request".
- `when` is a JSON Schema of the record `{source, kind, id, principal,
  trust, data}`, checked when the server is configured. Mind that
  `properties` and `required` hold only for objects: say `type: object`.
- An event that waited longer than `max_age` in the inbox or the queue is
  acknowledged with its id, `credits: 1` (it took one), `dropped: true` and
  `reason: "expired"`, and no cursor; see `doc/event-durability-sdd.md`,
  section 17.
- A dropped event is acknowledged with its id, `credits: 0` and
  `dropped: true`, and no cursor: a cursor must not pass an event that is
  still on its way to a publish. `list` counts it as `dropped`.
- A rule may name a decider instead: `{when: ..., decide: inbox,
  timeout: 120}`. The event takes its credit and waits while a `fyai
  decide` child, given the resolved decider and where the requests of the
  session go, chooses. `drop` acknowledges it with `dropped: true`;
  `reply` calls the bound `reply` action of its kind with the arguments
  and acknowledges it with `answered: true`; `defer` delivers it after its
  `seconds` (at most a day); any other option wakes the model with
  "The decider NAME chose OPTION: ARGS" after the data. A decision that
  fails, times out, or a reply that fails, wakes, so no event is lost to a
  broken decider. An event that waits for a decision when the server
  goes is not acknowledged, and the server sends it again. `list` counts
  `decided` and `deciding`.
- Without credential isolation the child gets the key of the session in
  `<PROVIDER>_API_KEY`, in its own environment only.

## Routing and decision models

Each record goes through a route, in order: rules, then a decision model,
then the agent. Each step can end the route.

```yaml
sources:
  slack:
    command: [python3, -u, slack-source.py]
    env_file: slack.env
    principals: {U0OWNER: owner}
    route:
      - when: {trust: [anyone]}
        do: drop
      - when: {kind: message, data: {text: {pattern: "^ping$"}}}
        do: {action: react, args: {name: white_check_mark}}
      - decide: triage
      - do: wake
decide:
  triage:
    model: fast
    instructions: |
      Triage Slack messages for the fyai maintainer.
    decisions: [drop, wake, defer, reply]
```

### Rules

`when` matches fields of the record with the schema validator: the match is a
JSON Schema of the record. No new matcher language, and a rule is checked
against the kind schema at load time.

### Decisions as tools

An event kind with a schema and a set of bound actions is exactly the shape of
a forced tool call:

| Event source | Model request |
|---|---|
| record `data`, framed as external | user content |
| route `instructions` | system |
| built-in decisions and bound actions | tools, each with a JSON Schema |
| "pick one" | `tool_choice`: `{"type": "any"}` (Messages), `"required"` (Chat, Responses) |
| the answer | one tool call, validated with `fyai_schema_validate()` |

Built-in decisions:

| Decision | Arguments | Effect |
|---|---|---|
| `drop` | `reason` | The record is stored as handled; nothing wakes. |
| `wake` | `summary`, `priority` | Deliver to the agent, with the summary in the card. |
| `defer` | `until`, `reason` | A named wait that delivers the record later. |
| `batch` | `key` | Hold records with the same key and deliver them together. |
| an action | its unbound arguments | Call the source tool, e.g. reply directly. |

So the handshake already holds everything a decision model needs; supporting
decision models adds no field to the protocol. A local model with a grammar
gets the same tools turned into a grammar, as `doc/provider-grammars.md`
describes for the providers.

The decision is stored with the record: who decided, with which model, and
the call. A wrong triage can be audited and turned into a rule.

A decision step has a cost cap and a timeout; on either it falls through to
the next step of the route, so a broken triage wakes the agent rather than
dropping a message.

### Decision models, as built

A decision model is not a kind of model but a way to call one: the model
must call a tool, and the call is checked. Three pieces carry it, each
usable alone:

1. **`tool_choice`** (configuration, and a persona key): `auto`,
   `required`, `none`, or a tool name. Chat and Responses spell it
   `required` or a function by name; Messages `any` or a tool by name. A
   name that the request does not offer is `auto`. A provider that cannot
   force a choice, such as the Claude Code CLI, is asked again in text by
   the caller.
2. **`fyai decide`**: the one-shot decision, in a process of its own. A
   decider (`decisions/NAME`, or `--options` and `--instructions`) is a
   set of options, each a description and a JSON Schema of its arguments.
   Each JSON input is a fresh, unpublished conversation whose only tool is
   `structured_output`, with the schema `{decision, arguments}` and an
   if/then per option; the choice is forced to it. A call that fails is
   answered with the problems and tried again; a text answer is asked
   again twice. One JSON line goes out per input. Standard output carries
   only the decisions. A route and `fyai source decide` spawn it.
3. **A persona with `result_schema`**, usually with `tool_choice:
   required`: an agent on a decision model. It is offered
   `structured_output` with the schema beside its own tools, ends by
   calling it, and its report is the result as JSON. One that ends in text
   is asked again twice, then fails.

**Canned decisions.** `data/decisions.yaml`, embedded in the binary,
ships options (`drop`, `wake`, `defer`, `reply`, `yes`, `no`, each with a
description and a schema) and deciders (`triage`, `yes-no`). A decider
of the configuration names them instead of spelling them out:

```yaml
decisions:
  inbox:
    use: triage                    # its instructions and options
    options:
      wake: wake                   # a canned option by name
      drop: {use: drop, schema: {type: object, required: [why],
                                 properties: {why: {type: string}}}}
  quick: {instructions: Is this urgent?, options: ["yes", "no"]}
```

A configured decider with the name of a canned one replaces it.
`fyai decide --list` shows both.

### Chains of deciders, as built

A decider in a loop is an agent whose every step is one isolated decision
over a state. The first piece is the chain: an option with `then: NAME`
hands the input on to the decider NAME.

```yaml
decisions:
  screen:                          # cheap: is it worth a look?
    model: typesafe/jev-latest
    options:
      noise: {description: Nothing to do}
      real: {description: Someone should act, then: route}
  route:                           # dearer, on a chat model
    model: gpt-6-luna
    options: {billing: ..., other: ...}
```

- The first step decides on the input; each later step on
  `{input, steps}`, where a step is `{decider, decision, arguments,
  probability?}`. A decider can hand on to itself and see what it chose.
- An option without `then` ends the chain; its decision is the line, which
  adds `steps` when there were any. An error ends it too, with the steps.
- `max_steps` of the first decider (8) bounds it.
- Each decider runs on its own model, decision or chat, with its own
  fallback. The deciders of a chain are resolved and set up before the
  first input: a `then` that names no decider fails at once. A switch to
  the model of a decider is not stored.
- Routes and `fyai source decide` see only the last decision.

### Tool steps, as built

An option with `tool: NAME` runs that tool with the arguments of the
decision, and the decider of `then`, else the same one, decides again on
`{input, steps}`; the step adds `tool: {name, ok, result}`.

```yaml
decisions:
  probe:
    max_steps: 6
    options:
      look: {description: Run a command to learn more, tool: exec_command}
      done: {description: Enough is known, schema: {...}}
```

- The schema of the option is the tool's parameters unless it gives one.
  The tool must be one that the configuration offers (the allow lists of
  skills apply); anything else fails before the first input.
- The call runs as a tool call of a turn: `fyai_run_tool_calls` starts a
  turn at its tool stage, with no model request, so the call goes through
  the tool gate when one is in force, the allow list (narrowed to the one
  tool for the call), the sandbox, and the parallel or exclusive dispatch
  of a response. The decider's chat model is never offered the tool.
- A decision model can choose such an option, but a tool that needs text
  (a command) goes to its fallback, as any text argument does.

### The decide tool, as built

A session whose configuration has deciders (`decisions/NAME`) offers the
model the tool `decide {decider, input}`; a session without them does not.
The `decider` argument is an enum of the configured deciders, and the
description lists each with its own description. The canned deciders are
not offered on their own: a configuration names the ones it wants, with
`use` if it likes.

- A call runs `fyai decide --spec --input` as a child, as a route does
  (`fyai_selfjob_decide_start`): the decider runs on its own model, outside
  the tool sandbox, and through the credential channels. The input is the
  text the model gave, as a JSON string.
- The tool group waits for the child on the event loop, as for an MCP call,
  so the turn does not block the loop. An interrupt kills the child.
- The result is the decision line; a line with `error`, a failure or the
  time limit (120 s) is a failed call.
- It is not offered to a sub-agent (`FYAI_TOOL_NOT_FOR_CHILD`).

Use: a cheap gate before a step (`is this command safe?`), or a route
(`which persona takes this?`), where a decision model answers in a
fraction of a second.

### Scores and images on decision models, as built

- An `integer` argument with `minimum` and `maximum` 2 to 10 apart is a
  `score` question; its levels are the numbers, or `x-levels`. The answer,
  a fractional level, rounds to the nearest one.
- `fyai decide --image FILE` shows images to each decision, and a
  decider's `images: KEY` takes the data URLs of that key of the input,
  which leave the state. An input cannot name a file: a source must not
  make fyai read one and send it to a provider.
- On the wire, TypeSafe (`images: assets` of the provider) takes each image
  as an asset, `{type: image, format, data_base64}`, named in the state
  `{input, images: [image1, ...]}`, behind the header
  `TypeSafe-Danger-Zone-Images: true`. decisions-api.dev and the catalogue
  (OpenRouter) take a state array: the input as a text part, then
  `image_url` parts with data URLs.
- The chat fallback gets the images as parts of its user message; a chat
  model that takes no images refuses them.
- fyai does not resize. The `image_limits` table of `data/decisions.yaml`
  names, by a pattern on the model, the types and the side lengths that a
  decision model takes (Jev: PNG or JPEG, 280 to 1568 pixels a side); an
  image out of range is refused before the request, with the reason, and
  goes to the fallback. A model that no entry names is not checked.
- Checked live through OpenRouter (2026-11-26): Jev 1.14 and Perplexity's
  Decider v1.3 answer choice, noul and score questions, and image parts
  (Jev at 512 pixels; it refuses 256). Checked live against TypeSafe's own
  API (2026-11-26, key in TYPESAFE_API_KEY): Jev answers choice, noul and
  score questions, and an image sent as an asset (512 pixels); a 64-pixel
  image is refused by fyai before the request.

Not yet: images by https URL, and tools of MCP servers in tool steps
(`fyai decide` starts no MCP servers).

### Decision models of the System One API, as built

Some models are built to decide, not to write: TypeSafe's Jev is the
first, and decisions-api.dev serves it and others in the same format. A
request is `POST /v1/systemone` with `{model, state, questions}`; each
question is a `choice` among named options, a `score` on ordered levels,
or a `noul`, the probability that a statement is true. The answers carry
probabilities, and a choice its `confidence`. Up to eight questions go in
one request and are answered in parallel, in about a quarter of a second,
for input tokens only.

A decider whose `model` is `PROVIDER/ID` with a provider of the
`systemone` table of `data/decisions.yaml` runs on such a model. The
table holds the providers that the catalogue does not scrape:

| Provider | URL | Key | Answer |
|---|---|---|---|
| `typesafe` | `api.typesafe.ai/v1/systemone` | `TYPESAFE_API_KEY` | `{answers}` |
| `decisions-api` | `decisions-api.dev/v1/systemone` | `DECISIONS_API_KEY` | `{code, message, data: {result: {answers}}}` |

Else the model is looked up in the catalogue. scrape-providers lists
OpenRouter's decision models (`?output_modalities=decisions`) with the
capability `decisions`, and OpenRouter's endpoints with the protocols
`decisions` (`/api/alpha/decisions`) and `systemone` (`/api/v1/systemone`).
`openrouter/typesafe/jev-1.14` pins the provider, and a bare `jev-1.14`
takes the first that offers it; the request goes to the `decisions`
endpoint, else the `systemone` one, with the offering's model id and the
provider's key (`OPENROUTER_API_KEY`). The table wins a name both know:
`typesafe/jev-1.14` is TypeSafe's own API. A model with the capability
`decisions` cannot be the chat model, and completion does not offer it.

The secret `fyai:api-key/PROVIDER` serves when the variable is not set;
under credential isolation only the variable does. The decider's `url`
replaces that of the provider.

**Mapping.** The state is the input, as JSON. The options become one
`choice`, named `decision`, whose criteria are their descriptions and
whose instructions are the decider's. Each argument of each option that a
question can answer becomes one more, `aN`, asked as "Suppose that the
right option is X (...). DESCRIPTION": an `enum` of 2 to 255 values is a
`choice`, a `boolean` a `noul` (yes from 0.5). A `const` or a one-value
`enum` needs no question, and a `default` fills an argument that no
question answers. All the questions go in one request when they fit;
else the choice goes first and the arguments of the chosen option follow,
eight to a request.

**What it cannot do goes to the fallback.** Such a model writes no text,
and a choice can be unsure. The input goes to `fallback` when:

- the probability of the choice is under `min_probability` (of the option,
  else of the decider);
- the option has a required argument that no question answers, such as
  `wake.summary` of the canned triage;
- a request fails, or an answer lacks a question.

`fallback` names a decider, or is a mapping over this one (`{}` or `true`:
its options and instructions, on the session model). The fallback is a
chat decider as above, and its input adds what the decision model chose
("A decision model leans to 'billing', with probability 0.60, under the
0.80 that it needs."). Its line adds `classifier`, what the decision
model chose. Without a fallback, the line is an error that carries the
choice.

```yaml
decisions:
  inbox:
    use: triage
    model: typesafe/jev-latest
    min_probability: 0.8
    fallback: {}               # triage on the session model
```

The line of a decision model adds `probability` (of the option chosen),
`confidence` and `probabilities`. Routes and `fyai source decide` spawn
`fyai decide` and need no change.

Not yet: OpenAI's Decisions API, whose wire is not public. The key does
not pass through the transport of credential isolation. (Scores and
images came later; see "Scores and images on decision models".)

### Conversations and active branches

`conversation` lets a route keep a branch per conversation:

```yaml
    route:
      - do: {wake: branch-per-conversation}
```

Each Slack thread then runs in its own branch of the project, with its own
history and its own window, and its bound actions answer into its own
thread. A closed thread costs nothing.

**The model: a git project, not a lock manager.** Several sessions may have
one branch open. A session is *active* on a branch while it runs a turn
there, and *idle* otherwise. Usually one session writes and the others
follow, as people sharing a git repository know not to step on each other.
fyai adds no coordination by default:

- An idle session follows its branch: when the head moves under it, it
  takes the new turns into its transcript and its next request. Turns are
  immutable and appended, so following never rewrites what it showed.
- A session that publishes onto a branch that moved meets the existing
  conflict handling (`doc/branching.md` section 8, `branch/on_conflict`):
  `abort`, `rebase` or `fork`. A rebase moves whole steps, never a tool call
  without its results.
- Files are shared, as the working tree of a git checkout is shared. Two
  sessions that run tools on one tree at once can collide; that is the
  user's arrangement to avoid, as it is today with two terminals. A
  conversation may run in a view of its own (`view: true` on the route)
  when its work should land through `project_view apply`, but views are
  not required.
- When a project server runs (`fyai serve`, the fleet), it hosts one worker
  per branch and knows whether it is busy, so a message to a busy branch
  queues into its runner (`fyai_session_send`) instead of starting a second
  one. That is the arbiter when there is one; without it the conflict
  handling above is the arbiter.

**Branch per conversation.**

1. A kind names its conversation with JSON pointers
   (`conversation: ["/channel", "/thread_ts"]`); their values in an event
   are the key.
2. The route `do: {wake: branch-per-conversation, from: BRANCH, branch:
   PREFIX}` maps the key to the branch `PREFIX/VALUE/...` (`conv` by
   default), the values as they are: the source chooses them, so it knows
   the branch. A new key forks a branch from `from` with its store and none
   of its conversation, so it has the model, the system prompt and the tools
   of that branch; a known key resumes it.
3. The branch is run by a worker of the project server, one for each
   branch (`doc/fyai-fleet-sdd.md`). A sub-agent cannot run it: a sub-agent
   has no MCP servers, so it could not call the bound actions. An event for
   a conversation whose worker runs goes to it as a message; one for an
   idle conversation starts its next turn. See "Conversations in the
   project server, as built".
4. The branch name is the key, so a restart and a later event of the same
   thread find the branch by name; nothing is stored. A key that makes no
   branch name is the source's mistake: the event is rejected and says
   why. What a conversation means is
   the application's (a Slack bot is one example); fyai keeps no map of
   its own. User-defined entries in the store of a ref, readable by the
   model and the user, may later hold such data; not yet.
5. No limit on how many conversations run at once. A queue in front of
   them belongs to the ticketing work that comes later.
6. A conversation idle for `idle_branch` has its worker ended; its branch and
   its head stay, and a new event resumes it. Not built: `serve/idle_ms`
   ends an idle worker, and `idle_branch` is not read.
7. Bound actions of a record answer from the conversation's branch, as they
   do from the session. In the server, the worker calls them through the
   server.
8. The session sees a line for each live conversation in the live panel,
   and a report when one ends.

Work, in order: idle sessions follow their branch (needed by watchers of a
conversation too); the conversation key and the route; idle close; then
views on request. The key, the route and the workers are built, in the project
server. Several runners active on one branch at once, with
claims per event and leases at turn start, are left until a use needs
them.

**Following, as built.** A session waiting at its prompt, local or the
worker of a split session, looks every 500 ms whether its branch moved,
and again before a turn starts. With no turns of its own unstored it
takes the new head and merges the store three ways; a configuration that
changed applies. A worker sends the turns to its client as it sends its
own, and the transcript view shows them. A re-read of the branch table no
longer moves the entry that the next publish builds on: a publish onto a
branch that moved meets `branch/on_conflict` instead of overwriting it.
The same tick shows the warnings that came while the session was idle.

**Conversations in the project server, as built.** The project server
runs the conversations; the session that runs the event source keeps it.
That session, the *owner*, is any session of the project at the server: a
worker that the server started, or a terminal session that registered with
it. `fyai -b BRANCH serve` starts a parked worker on BRANCH, the *root
session*, and starts it again when it ends (three times a minute at most); it
does not idle out. `-b` before `serve` names the root session only: the
server does not pass it to its other workers.

The route `do: {wake: branch-per-conversation, from: BRANCH, branch: PREFIX}`
sends an event to its conversation. The kind names it with `conversation`,
JSON Pointers into the data; the branch is PREFIX (`conv` by default) and the
values, one component each, as they are: a string or an integer. An event
whose values are missing or make no branch name is rejected with the reason.
For each event, the owner:

1. makes the branch from `from` when it is new (without `from`, from its own
   branch), with the store of `from` and no conversation;
2. looks in the branch for the event: a turn that records its id says that a
   member took it already (the event is acknowledged as published and goes no
   further), and an entry of its lane says that it waits;
3. otherwise **commits the event to the inbox of the member's branch**, in the
   lane `conv.SOURCE` that only the owner writes, with the text for the model
   (doc/event-durability-sdd.md, section 16); the member need not run;
4. sends the event to the server as `fyai_conv_send` with the text for the
   model, the id of its acknowledgement, the lane and seq of the entry, its
   lineage (`--fleet-parent`) and its event sources as an `--mcp-config` for
   a new member.

The server finds the member, the worker of the branch, or starts it parked,
and delivers the event as a supervisor message with the id, the lane and the
seq. A member that took the entry from its inbox already joins the message to
it, and one that did not queues the text as an event of that lane; either way
one turn holds the event and the deliveries of the lane that come before it
are read first. The member sends `fyai_event_ack` when it has published the
turn that holds it and the fence of the lane has passed its seq; the server
passes it to the owner, which acknowledges the event to the source with
`branch`, the branch that took it. When a member ends first, or cannot be
started, the server tells the owner: the event is in the inbox of the member,
so the owner asks the server again, which starts the member, up to three
times, and then tells the source to send the event again, which finds the
entry and wakes the member. A member idle for `serve/idle_ms` ends; the next
event starts it again on the stored branch. The owner never reports itself
settled while it runs a source. With no project server to send to, the route
wakes the session as a plain `wake` does.

A member has no connection to the source. It starts with the sources of its
owner as servers of its controller (`--mcp-config`, type `sdk`), and a
configured server of the same name does not start in it, so a member that
inherited the configuration of the source does not open a second
connection. Its MCP messages go to the server, which passes them to the owner
(`fyai_conv_mcp`); the owner answers `initialize`, `ping` and `tools/list`
with the tools that the model sees (the arguments that the kind binds
removed, `event` added) and runs `tools/call` through its own MCP client, so
the arguments that the event binds are filled from its record there. The owner
keeps the ids of the last 16 events that it sent to each member. A call that
names another event gets a tool error, "that event is not of this
conversation", which the model can read and correct; one that names none gets
the newest event of the member. When the owner is gone, a member's calls get
an error that the source is not connected.

The delivery with an acknowledgement is the server's, not the
conversations': `fyai session send` with `start` or `wait` uses it too
(doc/fyai-fleet-sdd.md, section 7).

A line source names conversations from its JSON lines: `conversation: /room`
(or a list) on a `lines:` entry, `--conversation POINTER` of `fyai source
lines`.

`/event SOURCE KIND JSON [--id ID]` (`/mcp event NAME ...` is the deprecated
alias) makes an event as if the source had
sent it, to try the routes: it is checked and routed as any event, and the
source hears neither its acknowledgement nor its rejection. A bound action
that the model calls for it runs on the source as for a real event.

Where an event goes (`mcp_event_receive`, `mcp_event_route`,
`mcp_conversation_branch`):

```mermaid
flowchart TD
    E[notifications/fyai/event or /mcp event] --> V{schema and principal pass?}
    V -- no --> X[rejected]
    V -- yes --> R{first matching rule}
    R -- drop --> D[dropped, acknowledged]
    R -- decide --> DM[decider chooses drop or wake]
    R -- wake / no rule --> W[wake this session]
    R -- "wake: branch-per-conversation" --> K{kind names a conversation?}
    K -- no --> W
    K -- yes --> B{"PREFIX/VALUE/... a branch name?"}
    B -- no --> X
    B -- yes --> S{a project server to send to?}
    S -- no --> W
    S -- yes --> O[owner: make the branch, send fyai_conv_send]
```

One event, from the source to the reply:

```mermaid
sequenceDiagram
    participant Src as Source
    participant Own as Owner session (root on BRANCH)
    participant Srv as Project server
    participant Mem as Member on conv/C1/1.1
    participant M as Model

    Src->>Own: notifications/fyai/event (id, data)
    Own->>Own: route: conv/C1/1.1, make the branch from `from` if new
    Own->>Own: commit the event to the inbox of the member (lane, seq)
    Own->>Srv: fyai_conv_send (branch, text, ack, lane, seq, mcp_config, parent)
    alt no member on the branch
        Srv->>Mem: start a parked worker<br/>--mcp-config {"src":{"type":"sdk"}}
    end
    Srv->>Mem: control_request fyai_message (text, ack)
    Mem->>M: [message 'src'] event text
    M->>Mem: reply(text) or reply(event, text)
    Mem->>Srv: control_request mcp_message tools/call
    Srv->>Own: control_request fyai_conv_mcp (branch, message)
    Own->>Own: event of this member? none named: its newest
    Own->>Src: tools/call reply(channel, thread_ts, text)<br/>bound arguments from the record
    Src-->>Own: result
    Own-->>Srv: control_response mcp_response
    Srv-->>Mem: control_response mcp_response
    Mem->>Mem: turn published
    Mem->>Srv: fyai_event_ack (id)
    Srv->>Own: fyai_event_ack (id, published)
    Own->>Src: notifications/fyai/ack (id, credits, branch)
    Note over Srv,Own: A member that ends unpublished, or cannot start:<br/>published false, event stays in inbox and owner retries
```

## Requests from the source

**Cancelled.** MCP 2026-07-28 deprecates sampling (SEP-2577), and fyai does
not offer it (`doc/mcp-modern-plan.md` §1). The text below is kept as a record.

A source can ask fyai for a decision with MCP sampling: `sampling/createMessage`
with `tools` and `toolChoice`. fyai answers with the decision model of the
source's config, under its cost cap, or asks the user when the config says
so. Example: the Slack source asks whether to follow a thread that a stranger
started. This is the same decision machinery run in the other direction.

## The event core, as built

What an event source is to the session lives in `src/events/fyai_evcore.c`,
apart from the MCP client. `struct fyai_evcore` holds the state of one
source: its kinds, the cursor that fyai acknowledged last, the credits, the
ring of ids that were seen (a resend is dropped), the ids of events that a
user made, the principals, the trust and the route of the configuration, the
counters of the live view and the last events that a bound action can
answer. The pipeline works on it and does not know the transport:
`fyai_evcore_receive` checks the id, the schema of the kind and the credit,
finds the principal and the trust, applies the route, keeps the record, and
delivers the event to the model or to a conversation; the acknowledgement
of a published turn, a rejection and a drop are accounted there too.

The transport is `struct fyai_evcore_ops`, which the source supplies:

| Operation | What it is |
|---|---|
| `noun`, `text` | what the source is called in a warning (`MCP server`), and, if it has one, its own text of an event for the model in place of the card of the core |
| `name`, `session`, `transient`, `arena`, `diag`, `cfg` | where the core reaches the session and its builders |
| `find` | the core of a source by name, or NULL when it is gone or cannot be told; an acknowledgement finds its source this way |
| `ack` | tell the source that `id` is done: the credit, the cursor, and the branch of the conversation that took it |
| `reject` | tell the source that its event is not taken, with the problems |
| `handled` | tell the source that `id` was dropped or answered without the model |
| `publish` | the live view has new counts |
| `has_conv`, `conv_sink` | whether this process hands conversations to a sink, and the hand-over |
| `decide`, `answer_line` | start the decider of a route; say how to answer the event |

An MCP server implements them with notifications on its connection
(`notifications/fyai/ack`, `rejected`). A source that fyai runs itself
acknowledges in the process, and a line source sends nothing back. The MCP
client keeps what is its own: the connection, the listing of the kinds, the
tools that the actions bind, and the decisions, which run a `fyai decide`
child and may reply with a tool call.

### The fleet as a built-in source

The supervision of fleet members (`src/remote/fyai_fleet_watch.c`) is the
first source that fyai runs itself. Its core is `ctx->fleet->ev`, and its
operations acknowledge nothing: there is no connection to tell, the credit
is local, and an event of a member needs no cursor. The source is `fleet`,
its one kind is `session_state`, and the principal is the member,
`PROJECT:BRANCH`, by the pointer `/session`. The data is `{session, branch,
state, last?, crashed?}` with `state` one of `waiting`, `idle`, `ended` (and
`running`, which the watcher does not send). The event has the id
`fleet-N`.

The text for the model is the one that a member has always had, `[session
'x' idle]` and the reply, `[session 'x' waiting]` and `[session 'x'
ended]`, which the operation `text` supplies instead of the card of the
core; without a route nothing changes, an idle change with no reply is still
not an event, and the fleet panel does not depend on the route. The
configuration has the keys of any source under `fleet.events`:
`principals` (a member to owner, known or anyone), `trust` (for a member that
is not listed, owner by default, unlike a source of MCP), and `route`, whose
rules do `drop` or `wake`. A change of a member whose trust is not owner
gets the note that its sender is not the owner. A rule has no `decide` and no
conversation here: a member has neither a decider nor a project server to
hand a conversation to.

```yaml
fleet:
  events:
    route:
      - when: {properties: {data: {properties: {state: {const: idle}}}}}
        do: drop
```

The source has a second kind, `session_notice`, for what the fleet itself did
about a member, which the member did not say. The data is `{session, branch,
state, reason}` with `state` one of `started`, `restarted` and `dropped` and
`reason` one of `root_lost` (the root was lost before its task started the
member), `process_lost` (the member's process was lost and it went on from its
last stored step), `crashed` (its process crashed and it was started again),
`queue_free` (a place became free for its queued task) and `queue_failed` (the
queued task could not start). The principal is the member, as for
`session_state`, so one route or one `principals` entry covers both kinds. The
text is the one that the model has always had, `[session 'x' restarted: its
process crashed; it goes on from its last stored step]` and the others, and a
rule on `data.state` or `data.reason` drops, say, every `queue_free` notice.

### The agents as a built-in source

A message that a session or the user sends to a session (`fyai session send`,
the `send` action of the `fleet` tool, a watching client that types) is an
event of the source `agents`, kind `message`
(`src/remote/fyai_agents_source.c`). The core runs in the **receiving**
session, as the core of the fleet does in a root session; the project server
stays the transport and the relay, `remote_deliver`, and keeps no event state.
Its operations acknowledge in the process, and the one thing that leaves the
session is the ack that the server waits for.

The data is `{principal, from, text}`. The id is the ack id that the server
gave the delivery, so a resend of the same id is dropped by the ring of the
core, or `agents-N` for a message with no ack. The text for the model is the
one it has always had, `[message 'FROM']` and the text as the body; the
operation `text` supplies it instead of the card of the core.

**Who sent it.** The principal is stamped by the server and never by the
sender. The server takes the process of the client from its socket
(`SO_PEERCRED`, `fyai_host_peer_pid`), and goes up its parents
(`fyai_host_pid_parent`) until it finds a worker of the server. A client that
is, or runs below, a session of the server (the shell of a tool that session
runs) is `.:BRANCH`, with `.` for the project of the receiving session; any
other client is `user`. A host that cannot tell the process makes every client
`user`. The name `FROM` that the model reads is what the client said, unless
the server knows it is a session, which is then named as it is: a session
cannot sign as another, and a terminal that says `--from .:main` stays the
user for the route and for the trust, while the model reads the name it said.
A session of another project server, such as the root of a fleet that sends
to a member, is not a worker of this server and is `user` here.

**Policy.** The configuration has the keys of any source under
`agents.events`: `principals` (a sender, `.:BRANCH` or `user`, to owner, known
or anyone), `trust` (for a sender that is not listed, owner by default, so
with no setting nothing changes) and `route`, whose rules do `drop` or `wake`.
A message of a sender whose trust is not owner gets the note that its sender
is not the owner. A rule has no `decide` and no conversation: a message has
neither a decider nor a project server to hand a conversation to.

**Two acknowledgements.** The sender is told twice. *Accepted*: the core
checked the message (schema, route) and queued it, and the worker answers the
request of the server; the server then answers `session send`, which reports
`accepted`. *Published*: the turn that holds the message is published, the
worker sends `fyai_event_ack`, and `session send --wait` returns. A message
that the core does not take is not queued, and the worker answers the request
with the reason; the server hands it to the sender, and the send fails. A
route that drops a message is such a refusal, `dropped by a route of
agents.events`, and not a silent drop: the sender must know that nobody read
it. The credit is local, as for the fleet, so a flood of messages is not
refused for lack of credit; the model reads them in order.

An event that a conversation route of another source sends to a member
(`fyai_conv_send`) is not a message of `agents`: its owner has already run it
through its own core, so the server marks the frame `conversation` and the
member queues it as it is.

Any other `fyai_message` is a message of `agents`. One that the server stamped
has the principal of its sender. One without a principal comes from the client
that drives the session, a supervisor over the Agent SDK protocol, and has the
principal `supervisor`: `agents.events` trusts it as the owner unless
`principals` says otherwise, a route can drop it, and a drop or a refusal is
the error of that `fyai_message` request. (Before, such a message went to the
model with no check.)

```yaml
agents:
  events:
    principals:
      user: known
    route:
      - when: {properties: {principal: {const: ".:main"}}}
        do: drop
```

### The monitor as a built-in source

What the monitors of the model print, and how each ends, are events of the
source `monitor` (`src/tools/fyai_monitor_source.c`): the `monitor` tool, and a
shell call with `background`, which is a quiet monitor. The core runs in the
session of the model, in the jobs of the session, and its operations
acknowledge nothing: nobody waits for the output of a command, and a loss is
reported by the core as for any source.

There are two kinds, and the principal of both is the name of the monitor
(`/monitor`), so a route and `principals` tell one monitor from another:

| Kind | Data | Text for the model |
|---|---|---|
| `lines` | `{monitor, lines}`: the complete lines of one chunk, as printed, each ending in a newline (a last line with no end has none) | `[monitor 'NAME'] LINES` |
| `ended` | `{monitor, state, seconds?, events?, status?}` with `state` one of `ended`, `failed`, `limit` (`seconds` is the limit), `stopped` (`events` is the most it may send) or `shell` (`status` is the result of a command in the background) | `[monitor 'NAME' ended]`, `... ended with a failure]`, `... ended: its time limit of N seconds passed; start it again to go on]`, `... stopped: more than N events; start it again with a narrower filter]`, `[shell 'NAME' ended: STATUS]` |

**No setting changes nothing.** The text is the one the model has always had;
the operation `text` supplies it instead of the card of the core. The batching
of a chunk into one event, the cap of events that stops a firehose monitor, the
live panel and the waits (`wait` for a monitor matches the text) are the
monitor's own and stay as they were. Only the delivery goes through the core.

**Policy.** The keys of any built-in source, under `monitor.events`:
`principals` (a monitor name to owner, known or anyone), `trust` (for a monitor
that is not listed; owner by default, since the model started it) and `route`,
whose rules do `drop` or `wake`. A rule that matches the principal drops the
lines and the end of one monitor and leaves the others; a rule on `data.lines`
(a JSON Schema `pattern`, with `required: [lines]`, or it also matches an
`ended` event, which has no `lines`) drops the lines that match, which is a
filter that needs no change of the command. A monitor whose trust is not owner gets the
note that its sender is not the owner: its lines are data, not requests. There
is no `decide` and no conversation.

```yaml
monitor:
  events:
    route:
      - when: {properties: {principal: {const: noise}}}
        do: drop
```

A third kind, `restarted`, is the command that ran again after the session was
lost: the data is `{monitor, what}` with `what` `monitor` or `shell`, the word
that the text opens with (`[monitor 'NAME' restarted: the session was lost and
the command ran again; its earlier output can print again]`). Its principal is
the monitor too.

A dropped event is gone: the model never reads it. It still counts towards the
cap of events of the monitor, which counts what the command printed before the
route sees it, so a firehose monitor is stopped as before, and the model is
told only if the route lets `ended` pass. The end of a
monitor is queued behind the turn, as it always was, so a route that drops
`ended` leaves the model without the news that the command ended.

### The sub-agents as a built-in source

What became of the sub-agents of the model (the `agent` tool with `background`,
and `agent_message`) are events of the source `subagents`
(`src/tools/fyai_subagents_source.c`), a source of its own and not a kind of
`agents`: `agents` is the messages that other sessions send to this one, with a
principal that the server stamps, and a sub-agent is a child of this session.
The core runs in the session of the model, in its jobs, and acknowledges
nothing. The principal of both kinds is the name of the sub-agent (`/agent`).

| Kind | Data | Text for the model |
|---|---|---|
| `lifecycle` | `{agent, state, report?}` with `state` `finished` (`report` is the report), `failed` (`report` is why; none says "no reason was recorded") or `restarted` (its session was lost and it went on from its last stored step) | `[agent 'NAME' finished]` and the report on the next line, `[agent 'NAME' failed: WHY]`, `[agent 'NAME' restarted: ...]` |
| `notice` | `{agent, state, ask?, reason?}` with `state` `queued` or `not_queued` (a message to the agent), `waiting` (the agent waits for the answer to the question `ask` of `ask_parent`) or `ask_not_queued` (the question was not queued, for `reason`) | `[agent_message 'NAME' queued]`, `... not queued]`, `[agent 'NAME' is waiting for input: ask_parent 'ASK']`, `[ask_parent 'NAME' not queued]` and the reason on the next line |

**No setting changes nothing**: the text is the one the model has always had, and
a sub-agent is trusted as the owner is, as the model started it. The report of a
sub-agent is what a child wrote, and it is read as before; with `trust` or
`principals` that make an agent a stranger, the core adds the note that its
sender is not the owner, so the report is data and not a request. A name that
cannot stand in the quotes of a header (a quote, a line break or `]`) gets the
frame of external data, which is the safer reading. The text of a message that a
child sends to its parent (`agent_message`, `ask_parent`) is not here: it passes
as it did, with its own reply.

**Policy.** `subagents.events` takes `principals` (an agent name to owner, known
or anyone), `trust` (for an agent that is not listed) and `route`, whose rules do
`drop` or `wake`, as every built-in source does. A rule on `principal` drops the
events of one agent; a rule on `data.state` drops, say, every `queued` notice and
leaves the end of the agent. A dropped event is gone: a parent that never reads
`finished` has no news that its agent ended, which is what the rule asks for.
`/event subagents KIND JSON` makes one by hand.

```yaml
subagents:
  events:
    route:
      - when: {properties: {data: {properties: {state: {const: queued}}}}}
        do: drop
```

### Durable deliveries

An event of a built-in source is committed to the inbox of the branch when
the core accepts it, in the lane of its source, and the turn that takes it
passes the fence of the lane with the root that stores the turn, so a session
that is lost does not lose it and a restart takes it once
(`doc/event-durability-sdd.md`). `fyai inbox list` shows what waits; `fyai
inbox add BRANCH LANE TEXT` adds a delivery as another writer would. The
`accepted` answer of `session send` follows the commit. An event of a source
that sends again (MCP, attached) is not committed on accept: the source keeps
it until the published ack, and the turns keep its id so that a resend after a
restart is dropped. A kind sets `durable: true` or `false` to override the
default of its source; the `lines` of a monitor are not durable.

### What is on the event core, and what is not

Every notice that a session injects as a turn for the model is either an event
of a source, with a principal, a trust and a route, or the session's own
bookkeeping, which has no sender.

| Notice | Source and kind |
|---|---|
| A change of a fleet member (`[session 'x' idle]`, `waiting`, `ended`) | `fleet`, `session_state` |
| What the fleet did about a member (`started`, `restarted`, `dropped`) | `fleet`, `session_notice` |
| A message of another session, the user or a supervisor (`[message 'x']`) | `agents`, `message` |
| What a monitor printed, how it ended, that it ran again | `monitor`, `lines`, `ended`, `restarted` |
| A sub-agent that finished, failed or started again; a message to it or a question of it that was or was not queued | `subagents`, `lifecycle`, `notice` |
| An event of an MCP or attached source | the source, its kinds |
| A wait or a timer that fired (`fyai_wait.c`) | plain: the session set it itself |
| A question or a pending result of a tool (`fyai_asks.c`, `fyai_pending.c`) | plain: it answers a call of this session |
| A decision on a setting (`fyai_settings.c`) | plain: the user decided it in this session |
| Text typed into an agent's pane (`input` of the agents view) | plain: it is the user's input, with no sender to check |

A plain notice has no schema, no credit and no route, and nothing in it says
who sent it, so a route would have nothing to match. The text of a message
that a child agent sends to its parent (`agent_message`, `ask_parent`) is the
delivery of that message, with its own reply, and is not one of the notices
above.

### `/event`: an event by hand, of any source

`/event SOURCE KIND JSON [--id ID]` makes an event as if SOURCE had sent it,
to try the routes of a source and the text that the model reads
(`src/cmd/fyai_cmd_event.c`). SOURCE is an event source of the MCP client, one
that fyai starts or one that attached, or a built-in one: `fleet` (kind
`session_state`), `agents` (kind `message`), `monitor` (kinds `lines` and
`ended`) or `subagents` (kinds `lifecycle` and `notice`). A source of the MCP
client of that name wins over a built-in one.

The event is checked against the schema of its kind and goes through the
principals and the route of the source as any event; a built-in source uses
`fleet.events`, `agents.events` or `monitor.events`. The source hears neither
its acknowledgement nor its rejection (the manual ids of the core), and a
bound action that the model calls for it runs on the source as for a real
event. The id is `manual-N-TIME` unless `--id` gives one; a rejected event
fails the command with the first reason, and an id that fyai has seen is
refused. `/event agents` needs a session that takes messages (a terminal
session or one that a server serves) and fails in one that does not.

`/mcp event NAME KIND JSON [--id ID]` is the older command: it stays as a
deprecated alias for a source of the MCP client, with the report
`mcp: event ID of NAME`.

## Line sources

A program that prints lines and speaks no JSON-RPC:

```yaml
sources:
  build-log:
    lines: tail -F build.log
    kind: line
    schema: {type: string}
```

fyai wraps it: each line is a record, there is no cursor, and a full output
buffer pauses reading the pipe. `monitor` becomes a model-started line
source with the time limit it has now.

**As built.** A line source is an entry of `mcp/servers` with `lines`:

```yaml
mcp:
  servers:
    build-log:
      lines: tail -F build.log
      kind: line                  # default
      json: false                 # parse each line as JSON
      schema: {type: object}      # or the path of a file; needs json
      cursor_file: build.offset   # resume after the acknowledged offset
```

It is the server `fyai source lines` of the running executable, with the
command run through `/bin/sh -c`, and `events: true`. `lines` takes the
place of `command` and `transport`; `cwd`, `env`, `principals`, `trust`
and `route` apply as to any source, and it starts again when it goes
down. An inline schema goes to the verb as `--schema-json`. `monitor` is
left as it is.

`cursor_file` is removed: fyai stores the
cursor in the branch store and gives it to the verb in `events/stream`
(`doc/mcp-modern-plan.md` §13.2, §14).

## Verbs: adapters that are sources

The line wrapper and the decision step are useful outside a session, so each
is also a verb. Each verb is itself an MCP server on stdio with the Events
extension, so the verbs compose, a config entry can name them as a
`command`, and another harness can run them. Both use the shared server
module `lib/libfymcp/fyai_mcp_server.c` (plan §13.1 and §13.2).

### `fyai source lines`

```sh
fyai source lines [--kind NAME] [--json] [--schema FILE] -- COMMAND...
```

Runs COMMAND and serves its lines as events of one type, `--kind` (default
`line`), with `delivery: ["push", "poll"]`, `payloadSchema` from `--schema`
or `--schema-json` (else `{type: string}`), and an `inputSchema` with no
properties. With `--json` each line is parsed as JSON and checked against
the schema; a line that fails is not passed on. The watcher script of
"Problem" becomes:

```sh
fyai source lines --json --schema slack-message.json \
    -- tail -c +0 -F inbox.jsonl
```

The cursor is a byte offset in the output of the command: the end of the
last line that fyai stored. fyai gives it in `events/stream`, and the verb
skips that much output, so the command must print the same bytes from the
start each time, as `cat` or `tail -c +0 -F` of an append-only file does.
`--cursor-file` is removed. The id of an event is `line-OFFSET`, the offset
of its line, so a resend has the same id. `events/poll` serves at most
`maxEvents` lines. While more than 64 KiB wait to go to the client, the verb
stops reading the pipe of the command; this replaces credits. The command
starts when fyai lists the types. Its end is
`notifications/events/terminated {reason}` on each stream, and the server
stays until fyai goes.

The config form `lines:` in "Line sources" is this verb, started in process.

### `fyai source decide`

```sh
fyai source decide --decider triage [--model MODEL] -- SOURCE-COMMAND...
```

A proxy: it runs a modern source and passes everything between it and the
client as it is, but for `notifications/events/event`. Each event goes, in
order, to one long-lived `fyai decide` child as `{kind, id, data}`. A `drop`
is swallowed: it is not passed on, and nothing is sent upstream. Any other
decision is passed on with
`_meta["io.github.pantoniou.fyai/decision"] = {decider, decision, arguments}`;
fyai shows it after the data. An event whose decision fails, or that comes
when the decider is gone, is passed on as it came.

As built, the proxy calls no tool of the source for an action decision, and
adds no `decision` kind: a route of fyai with `decide:` does both jobs inside
fyai, with the reply action. The proxy is for a client that is not fyai, or
for a decider that should run beside the source. Its decider reads the
stored configuration of the project, and its key comes in the environment of
the server, which fyai does not fill with its own.

### `fyai decide`

```sh
fyai decide --schema kind.json --decisions decisions.yaml \
    [--instructions FILE] [--model fast] < events.jsonl
```

The plain filter: one JSON value in per line, one decision out per line, as
`{"decision": NAME, "arguments": {...}}`. No protocol, for scripts, cron and
CI: `git log --format=%s -20 | fyai decide --decisions release-notes.yaml`.
It uses the same one-shot forced-tool-call helper as the decision step of a
route, and the same cost cap and timeout.

All three use the mock provider in tests, which gives the decisions without
a network.

## Live view

A source is live work, as a shell or a sub-agent is, and is shown the same
way.

- **Work pane.** A source has a tile: its state (`starting`, `up`, `down`,
  `paused`, `failed`), its credits, counters of received, delivered,
  dropped and rejected events, and the summaries of its last events, one line
  each, with the decision of each one. Focus on the tile pauses, resumes or
  restarts the source, and opens a record.
- **Live panel.** When the tiles do not fit, a source has one line in the
  live panel: its state mark, its name, its counters and the summary of its
  last event. A source that is `up` and quiet takes no line unless
  `display/live_sources` asks for it; a source that is `down` always does.
- **Every MCP server.** The same line serves an MCP server without events:
  it shows while the server starts, has calls in flight, needs a login, or
  is down. `/mcp status` stays as the full table.
- **Tools.** `list` takes the kind `sources`, with the counters and the open
  records. `wait` with `for` takes a source name and returns with its next
  delivered record. `cancel` stops a source started with `source_start`;
  a configured source is paused instead.

A source writes its own diagnostics, as MCP `notifications/message`, to the
log of the tile, not to the transcript.

## Compaction and archive

A bridge runs for days. Three things grow without bound: the conversation,
the stored records, and the reflog. Each needs a policy, set per source with
defaults for all.

```yaml
sources:
  slack:
    retain:
      compact_at: 0.6        # compact when the window is this full
      archive_after: 7d      # move handled records out of the arena
      keep: 90d              # delete archived records after this
      idle_branch: 2d        # close a conversation branch after this
```

### The conversation

fyai compacts only on `/compact` today; a request that does not fit is
refused (`doc/context-compaction.md`). A long-running session needs automatic
compaction, between turns, when the window is `compact_at` full. Compaction
there knows about records:

- An open record, one with no answer and no decision, is kept as it is, with
  its id, so a bound action still finds it after the compaction.
- A handled record becomes one line: its summary, its decision, and the
  action that answered it. The record itself is still in the arena or the
  archive, by id.
- The routing instructions and the trust map are in the system turn, and a
  compaction keeps them.

Branch per conversation keeps each window small, which is the better answer
for a chat bridge: a thread has its own history, and a closed thread costs
nothing. A branch idle for `idle_branch` is closed: its last head stays in the
reflog, and a new event of the same conversation resumes it.

### Records

A handled record older than `archive_after` leaves the arena for an archive:
append-only segments, one per source and day, under the project `.fyai`.
The arena keeps a stub: id, time, summary, decision, and where it went. An
`events` tool and `fyai events` verb search the stubs and read an archived
record back. After `keep` the segment is deleted.

An open record is never archived. A record that stays open longer than
`archive_after` is shown in the live view as stale.

The set of ids that fyai has seen, used to drop resends, needs no bound of its
own: a source resends only events after the acknowledged cursor, so only the
ids after that cursor must be kept.

The source trims its own journal on acknowledgement, as `slack-source.py`
trims `inbox.jsonl`. fyai does not reach into it.

### The reflog

Each delivered event and each turn publishes a head, so a bridge fills the
reflog. `fyai gc --keep-reflogs N` bounds it, but GC needs a quiescent arena,
and a bridge never stops. Two options, see "Open questions": a session runs
GC itself when it is idle and holds no open record, or GC learns to run
beside one live writer.

## Slack bridge as a source

A `slack-source.py` replaces the bot, the watcher and the reply script of
"Problem":

```python
# Sketch: an MCP 2026-07-28 server with io.modelcontextprotocol/events.
# - server/discover: capabilities tools and
#   extensions["io.modelcontextprotocol/events"].
# - events/list: the 'message' type, delivery push, its payloadSchema, and
#   _meta["io.github.pantoniou.fyai/kind"] with principal, conversation
#   and actions.
# - Socket Mode handler: filter as now, append to inbox.jsonl.
# - events/stream {cursor}: send notifications/events/active, replay the
#   lines of inbox.jsonl after the cursor, then send new ones as they come.
# - notifications/events/heartbeat: send only while the Socket Mode
#   connection is up; the cursor in it lets the source trim inbox.jsonl.
# - declare io.github.pantoniou.fyai/delivery with credits: true.
#   notifications/io.github.pantoniou.fyai/outcome: on published, trim
#   inbox.jsonl to the cursor; on answered, swap the :eyes: reaction for
#   :white_check_mark:; on dropped, mark the message as skipped.
# - tools: reply(channel, thread_ts, text), react(channel, ts, name).
```

`inbox.jsonl` stays as the source's own journal, so messages that arrive
while no session runs are kept. The offset file, the watcher script, the
polling for liveness, and the token loading in every reply go away.

## Work, in order

1. Record type in the event queue; text events become records of source
   `fyai`.
2. MCP client: offer `fyai/events`, serve inbound notifications through
   `jsonrpc_conn_serve()`, `fyai/events/list` and `list_changed`, validate
   kind schemas at listing and data per event, `rejected`, `ack` on publish,
   credits, health and restart.
3. Live view: source tiles, the live panel line for sources and MCP servers,
   `list` and `wait` on sources.
4. `fyai source lines`, then line sources in config and `monitor` on top.
   This is the first thing the Slack bridge can use.
5. Bound actions in the request tool set.
6. Trust levels and rules.
7. A one-shot forced-tool-call helper in the provider layer; `fyai decide`
   on it; then the decision step of a route and `fyai source decide`. Verify
   `tool_choice` support per grammar, including the Claude Code backend.
8. Automatic compaction that keeps open records; record archive and stubs.
9. `source_start` (built).
10. Branch per conversation, with idle close.
11. The wire moves from `fyai/events` to the Events extension on MCP
    2026-07-28, with the heartbeat as health and the cursor per
    subscription key (`doc/mcp-modern-plan.md` step 9), and Claude Code
    channel servers become sources (plan step 10). This replaced the old
    item 11, sampling requests from a source, which is cancelled.
12. GC beside a live session; durable hosting in `serve` or the fleet.

State: 1 to 7 and 9 are built, and 2 but for `ping` on an interval
(restart is built; the heartbeat of item 11 takes the place of `ping`). Of
10, idle sessions follow their branch, and the
conversation key, the route, the template branch and the workers are built in
the project server, with the source in the owner session; idle close by
`idle_branch` and views are next. 8, 11 and 12 are not started. Of 12, the
root session of `fyai -b BRANCH serve` keeps a source running; GC beside a
live server is not built.

Gaps of what is built:

- Health: no `ping` on an interval, so a source that hangs with its pipe
  open is not found down. Plan step 9 closes it: a subscription with no
  message for 3 × `heartbeatMs` is down, and a stdio source restarts.
- Records of events with bound actions live in memory, 64 per source: a
  restart of fyai forgets them ("Records").
- `fyai source decide` calls no action of the source for a decision (see
  below).
- Sub-agents get neither `source_start` nor `decide`, and no MCP servers.
- Decisions: no images by https URL; no MCP tools in tool steps; the key
  of a decision model only from its environment variable under credential
  isolation; the `decide` tool passes its input as text only.
- A server over HTTP whose session the server ended (404 on the stream)
  is shown `no-events`; fyai does not initialize it again.

**Actions in the proxy, under discussion.** For a client that is not fyai,
`fyai source decide` would act on a decision whose option names an action
of the kind (`reply`, `react`): call that tool upstream with the bound
arguments filled from the event, acknowledge the event `answered`, and
not pass it on. Its calls take an id space of their own on the connection
it shares with the client, and their answers do not reach the client. An
action that fails passes the event on with the decision and the error.
It acts with nobody to review and without fyai's trust levels, so it acts
only when asked (`--act`), perhaps only for principals named on its
command line. Open: build it now, or after storing records, which the
conversation work needs more.

Tests use the mock provider and a small Python or C source in `tests/`, in
the style of the existing MCP test servers.

## Open questions

- Should the proxy act on decisions, and by default or only with `--act`?
  See "Actions in the proxy" above.
- Resolved: delivery stays at least once with dedup by id. The cursor stored
  on publish costs a resend after a crash between delivery and publish, and
  the id ring drops it. The Events extension gives the same guarantee.
- `/clear` of the session does not touch the conversation branches: they
  are found by name, and each is cleared on its own.
- Should a source be able to declare its route defaults (a suggested
  `decide` for its kinds), or is routing only the user's config?
- GC in a session that never stops: GC when idle with no open record, or GC
  that runs beside one live writer?
- Is the archive a format of its own, or the textual export format
  (`doc/textual-export-format.md`) in segments?
- Should automatic compaction exist for every session, or only for a session
  with sources?
- Resolved: Claude Code channel servers are accepted through an adapter, as
  sources with one event type, `channel`, on the legacy era
  (`doc/mcp-modern-plan.md` §10).
