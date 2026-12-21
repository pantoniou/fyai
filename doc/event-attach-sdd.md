# Software Design Document: Attached event sources

- **Project:** pantoniou/fyai
- **Status:** Steps 1 to 4 of section 13 are built (see sections 1.1 to
  1.4); the rest is design. It rests on the event core (`src/events/fyai_evcore.[ch]`,
  see `doc/event-sources-sdd.md`, "The event core, as built") and on the
  project server (`doc/remote-sessions-sdd.md`, `doc/fyai-fleet-sdd.md`).
- **Repository path:** `doc/event-attach-sdd.md`

## 1. Problem

Every event source of fyai today is one that fyai starts: a configured MCP
server over stdio or HTTP, a line source run by `fyai source lines`, or a
source the model started. fyai owns the process, its restart, its
credentials and its lifetime.

Some generators cannot or should not be started by fyai: a daemon that serves
many sessions, a bot that holds a Slack socket, a build system, a program in
another container or on another host, a script that a user runs by hand. They
should be able to **attach** to a running fyai, say what kinds of event they
make, and send events, with the same guarantees that a started source has:
validation, credits, trust, routes, acks, at-least-once delivery.

The first attach is over a unix domain socket, where the file permissions are
the authority. The second is over HTTPS, where a token is.

## 1.1 Step 1, as built

A generator attaches over the unix socket of `fyai -b BRANCH serve` and is an
event source of the root session. What differs from the design below:

- **The owner is the root session.** The server hands an attach to the live
  session that `-b BRANCH serve` runs. With no such session the attach is
  refused (`no session of this server runs event sources`); a generator
  retries. A session that registered with the server does not own sources
  yet, and the server does not wait for an owner (sections 5.1 and 14).
- **Frames.** `fyai_source_attach {name}` is a control request, answered by
  the owner's control response through the server (`{name, branch}` or the
  reason). After it the MCP messages are plain frames, not control requests:
  `{"type":"fyai_source_mcp","name":N,"message":{...}}` both ways, as
  `fyai_conv_send` and `fyai_event_ack` are, since an MCP message has its own
  ids. The server names the source from the accepted attach, whatever a frame
  says. `fyai_source_detach {name}` goes to the owner when the generator's
  connection ends. The `project` and `version` fields of the request are not
  used: a server of projects refuses the attach, so use the socket of the
  project.
- **The owner reuses the MCP client.** An attached source is an MCP server of
  the transport `tunnel` (`jsonrpc_conn_tunnel`, as the `sdk` servers of
  `--mcp-config`) with events on: `fyai_mcp_attach`,
  `fyai_mcp_attach_begin`, `fyai_mcp_attach_receive`, `fyai_mcp_detach` in
  `src/mcp/fyai_mcp.c`. The startup (`initialize`, tools, `fyai/events/list`),
  `list_changed`, `ping`, the live view, `/mcp` and the tools that a source's
  kinds bind are the ones of a source that fyai starts. The owner answers the
  attach first and then begins the startup, so the generator hears
  `initialize` after the answer. The tools of the generator are published as
  `mcp__NAME__*` and a call goes through the tunnel (they were not published
  until the fix of section 1.5: a call by name worked, but nothing listed the
  tools).
- **The name registry is the list of sources of the owner.** The first claim
  wins; a name that a source holds, or that `mcp/servers` gives to a server
  that fyai starts, is refused with a reason. A detach removes the source (it
  leaves every lookup), so the name is free for the next attach (step 2 keeps
  its state for the grace).
- **Configuration.** The entry `mcp/servers/NAME` with `attach: true` holds
  `principals`, `trust` and `route`; `fyai_mcp_start` starts nothing for it.
  A name with no entry attaches with the defaults (`trust: known`, no route);
  the `listed` rule of section 9 is not built. The owner reads the entries
  from `cfg->mcp_servers` at the time of the attach. A first version kept a
  copy from the last MCP start, because a `--config` file did not survive a
  derive of the configuration; it does now: an explicit `--config` is a
  layer of the invocation beside `--set` (`cfg->config_cli`), and every
  derive puts both over the configuration that the branch holds.
- **Not built:** `sources:`, `--listen-sources`, tokens, HTTPS, the client
  library. (The grace and the cursor per name are step 2, below.)
- **Test:** `serve_attach_source` with `tests/mock/mock_attach_source.py`:
  attach, kinds, a good event to its conversation (the ack carries the cursor
  and the branch), rejections with their reasons, a duplicate name, the name
  of a configured server, and the name free after a detach.

## 1.2 Step 2, as built

The lifetime of section 7, for the sources of step 1.

- **Detach keeps the state, for the grace.** `fyai_mcp_detach` takes the
  source out of every lookup as before, but its context stays with the
  state of the event core: the cursor, the ring of ids that fyai saw, the
  counts, the last event. `grace` (seconds, default 300, `0` keeps nothing)
  of the entry `mcp/servers/NAME` sets how long. The live view shows the
  source as `detached`.
- **Late acknowledgements count.** The acknowledgement of an event that the
  owner delivered before the generator went is found by the name of the
  source, which finds the detached one (`mcp_ev_find`): the credit returns,
  `delivered` counts and the cursor moves, but nothing is sent. An ack that
  comes after the grace is dropped: the event was delivered to the model, the
  generator sends it again, and fyai takes it as new (at-least-once).
- **Attach again within the grace resumes.** The new source takes the cursor,
  the ring and the counts of the detached one (`mcp_attach_inherit`), so a
  resend of an event that fyai has is dropped (`resent`), and the cursor is in
  the answer of the attach (`{name, branch, cursor}`) and in the `initialize`
  that follows (`experimental.fyai/events.cursor`, as for a source that fyai
  starts). fyai cannot tell the generator that comes back from another one
  that names itself the same: **whoever attaches with the name within the
  grace resumes it**. The socket permissions are the whole authority until
  the tokens of section 8; a live generator is never displaced (`runs
  already`).
- **The cursor outlives the session.** The cursor that fyai holds for a
  source is a member of the **store of the owner's branch** (`cursor`, source
  -> cursor), stored by the same root that stores the turn that holds the
  newest event of the source (doc/event-durability-sdd.md, section 3.3, as
  built in step 2 of that design). There is no file: step 2 of this design
  wrote `.fyai/sources/NAME.cursor`, and it was removed. A new source with no
  detached state starts from the cursor of the branch, so a restart of the
  owner, or an attach after the grace, tells the generator where fyai got to,
  and a cursor that is not published is never in it. The ring of ids is not
  kept for an event that went to a member of a conversation (its turn is on
  the member's branch): a generator that sends again what is before the
  cursor can be delivered twice.
- **Heartbeat.** `ping` (seconds, default 30, `0` never) of the entry: the
  owner sends the `ping` of MCP through the tunnel every that many seconds. A
  tick that finds the last ping unanswered is a miss; three in a row detach
  the source and the owner sends `fyai_source_close {name}` to the server,
  which closes the connection of the generator, so that it knows to attach
  again. A generator that answers within the interval is never closed.
- **A source that went is not a server of a member.** `fyai_mcp_source_config`
  (the `--mcp-config` of a conversation's member) skips a source that was
  removed, as it would have named the same source twice after a reattach.
- **Tests:** `serve_attach_resume` with the modes `resume`, `grace` and `mute`
  of `tests/mock/mock_attach_source.py`: the late ack and the cursor in the
  answer and in `initialize`; the resend that is dropped, and the room that
  holds each message once; the grace of one second, after which the cursor
  comes from the file and the ring is gone; and a generator that stops
  answering pings, whose connection closes after three of them.
- **Not built:** a limit on how many detached names an owner keeps (each
  stays until its grace ends, and the contexts of the session stay in its
  list until it ends, as for any removed source); the `source` rows do not
  show the age of a detach; a call of the tools of a generator while it is
  detached is not tested (the tools of an attached source are covered by
  section 1.5).

## 1.3 Step 4, as built: the client library

`python/fyai_source.py` (stdlib and threads; installed to
`share/fyai/python`) is the client of section 10. One `Source(name, kinds,
tools)` is an event source two ways: `run_attach(socket_path=None,
project=None)` attaches to the project server, `run_stdio()` serves the same
MCP messages on stdin and stdout for a source that fyai starts, so a source
runs either way from the same code (tested with a pipe; `slack-source.py`, the
stdio variant of the Slack source, still has its own protocol code and was not
ported).

- **API.** `send(kind, id, data, cursor=None, **extra)` queues an event
  (bounded, `QueueFull`; the cursor is a counter by default) and sends it
  within the credit that `initialize` and the acks give. `tool(name,
  description, schema)` is a decorator for the handler of a bound action: it
  returns a string or an MCP result, and an exception is an error result; it
  runs on a thread of its own, so a slow Slack call does not delay a ping.
  Callbacks: `on_ack(ack)` (an `Ack`: `id`, `cursor`, `credits`, `branch`,
  `dropped`, `answered`, `published`), `on_rejected(id, problems)`,
  `on_resume(info, forgotten_ids)`, `on_attached(info)`; `healthy()` makes
  `ping` an error while the generator's own connection is down.
  `start_attach` runs the attach on a thread and waits for the first one.
- **Finding the server.** An explicit path, `FYAI_SOCKET`, or
  `.fyai/unix/remote.sock` of a project directory or of the nearest directory
  above the current one.
- **Reconnect.** A connection that ends, a server that is not there, an
  attach refused with `no session` or `runs already`, and a `fyai_source_close`
  attach again after 500 ms, doubling to 30 s; the wait starts over after a
  connection that served. Any other refusal (a configured server of that name)
  raises `AttachRefused`.
- **Resend after the cursor.** The queue of events that fyai has not
  acknowledged survives the connection. After an attach the events up to the
  one whose cursor equals the cursor of the answer are forgotten (fyai has
  them; `on_resume` names them), and the rest are sent again, in order, once
  the kinds are listed. A cursor that matches no queued event forgets nothing:
  all are sent again, and fyai's ring drops what it has. Credit and the
  listed state start over with each connection. The library keeps no file; a
  generator that must survive its own restart keeps the events itself until
  `on_ack`, `on_rejected` or `on_resume` says to forget them, and `send`s them
  again (the Slack variant's journal).
- **Tests.** `tests/fyai_source_test.py` against a fake project server
  (16 tests: the attach frames and answers, ping and an unhealthy ping, a
  refusal for good and transient refusals, finding the socket, credits, ack,
  rejected and dropped callbacks, the bounded queue, tools, reattach, the
  growth and the cap of the backoff, resend after the cursor and after an
  unknown cursor, credit that starts over, and stdio), run by the case
  `fyai_source_library`; `serve_attach_library` runs a generator written with
  the library (`tests/mock/mock_attach_lib.py`) against a real server: acks
  with the cursor and the branch, rejections with their reasons, and a
  generator that starts again with a queue that holds an event fyai has, which
  the library does not send.
- **Slack.** `slack-source-attach.py` in the Slack project is the Slack side
  of `slack-source.py` on this library, with its README section and a test of
  the mapping with a fake Slack. It has not run against real Slack.
- **Deviations from section 10.** The raw `mock_attach_source.py` stays: it
  tests frames and refusals that the library hides (a second attach by hand,
  a mute generator). `list_changed` (a source that changes its kinds while
  attached) is not offered, and `initialize` does not hand the cursor to the
  generator: the attach answer does. There is no asyncio variant.

## 1.4 Step 3, as built: the `sources` key and `--listen-sources`

- **`sources`.** A mapping from a source name to its entry: `attach` (default
  true; `false` keeps the entry and refuses the attach), `principals`,
  `trust`, `route`, `grace` and `ping`. `fyai_mcp_attach` reads the entry by
  name from the configuration of the session when the generator attaches, so
  the routes and the principals are those of the configuration, not of the
  generator. The old entry of `mcp/servers` with `attach: true` is still an
  entry of the same name, as an alias: a name in both is the entry of
  `sources`. It is deprecated; the sample configuration keeps one line that
  says so.
- **`sources_attach`.** `listed` (the default) refuses a name with no entry:
  "the source is not listed in `sources`: list it, or set sources_attach:
  any". `any` lets every name attach with the defaults (trust `known`, no
  route), except a name that `mcp/servers` gives to a server that fyai starts
  and an entry with `attach: false`. This is the change from step 1, where an
  unlisted name attached with the defaults.
- **No `conversation` key.** Section 9 listed one. An attached source's kinds
  name their conversation (the generator lists it in the kind), so the key
  has nothing to do and is not in the schema.
- **`--listen-sources PATH`** (a global option; the key `sources_listen` is
  its default) opens a unix socket for a session that no server runs, so that
  a generator can attach to a plain `fyai -i` or `fyai run` session.
  `src/remote/fyai_source_listen.c` is the whole of it: it accepts the
  connections, answers `fyai_hello`, and for `fyai_source_attach` and
  `fyai_source_mcp` calls the owner code that the root session of a server
  uses (`fyai_mcp_attach`, `fyai_mcp_attach_begin`, `fyai_mcp_attach_receive`
  and `fyai_mcp_detach`, and the shared `fyai_source_attach_reply`), so the
  relay of section 5 is a direct call and the protocol is not repeated. A
  connection that closes detaches its source, with the grace of step 2. The
  owner closes a connection whose generator does not answer its pings. The
  socket has mode 0600 and the peer must be the same user. A socket that
  nobody serves is replaced (`fyai_remote_bind`, shared with `fyai serve`); a
  file, or a socket that answers, is refused: `--listen-sources` then fails
  the session, and the key `sources_listen` only reports it, so that two
  sessions of one project can have the same default. The socket is removed
  when the session ends. A sub-agent never listens.
- **Where it runs.** A terminal session is a child worker of its client, and
  the worker listens (`sdk_cmd_setup`, when no server runs it); a session
  that is not split, as `fyai run` is, listens in `fyai_prompt`. A worker of
  `fyai serve` does not listen, as the server is the front.
- **Tests.** `serve_attach_listed` (the listed names, the alias,
  `attach: false`, the name of a started server, and `sources_attach: any`),
  `listen_sources` (a generator written with the library attaches to a
  terminal session through the socket: the entry's route and trust apply
  before the generator connects, a dropped and a rejected event, an unlisted
  name refused, the socket removed with the session, a stale socket
  replaced, a socket that answers refused), and `serve_attach_resume` and
  `serve_attach_library` now list their names in `sources`.
- **Deviations and limits.** A session whose input is a pipe (`fyai -i` with
  a pipe on standard input) reads it in a blocking call and does not serve
  the socket until it returns, as a started source does not deliver in it
  either; the test uses a terminal. Without a terminal a plain batch run
  ends after its turn, which is before most generators attach. Section 4
  said `--listen-sources` makes the session "server and owner at once"; it
  is not a project server, and no client of `fyai serve` can use it.

## 1.5 The tools of an attached source, as found live and fixed

The first live run (the Slack bot attached to `fyai -b slack serve`) showed
that the member of a conversation had **no tools of the source**: asked for
its tools it listed only the `fyai.*` ones, said that `mcp__slack__reply` was
not among them, and answered in plain text, so nothing reached Slack. No test
had called a tool of an attached source (sections 1.1 and 1.2 said so).

**Cause.** `mcp_startup_settle()` folds the tools of a server into the
catalogue (`fyai_mcp_publish_tools()`) only for a source that the model
started or that started again, because a source that fyai starts at the
beginning is folded once for all of them. An attached source is ready in the
middle of the session, like a model-started one, but it was not in that list.
The catalogue lacked its tools. The owner's call by name did not use the
catalogue, so it worked; but the `tools/list` that a member sends to its
controller is answered from the catalogue (`fyai_mcp_server_tools()`), and so
is the list that the model of the owner reads.

**Fix.** A source that attached publishes its tools when it is ready, as a
model-started one does; a detach already publishes them again without it
(`mcp_remove_keep()`), so its tools go when it does.

**Test.** `serve_attach_tools`: a generator written with the library attaches,
registers `reply`, and sends an event of a kind that binds `room` of the
event to its argument; the member lists `mcp__slack__reply` in its first
request, the model calls it with the event id only, the generator's handler
receives `{room: r1, text}` (the bound argument filled from the record), and
the model reads the result. Without the fix the test fails at the first
request: the tool is not listed.

**Not covered.** A generator that changes its tools while attached
(`notifications/tools/list_changed` is ignored for any source, started or
attached; the library does not offer it); a member that started while the
source was detached has no tools of it, and keeps none after it returns.

## 1.6 The tools of an attached source in an interactive session

A user can open the branch of a conversation by hand (`fyai -b BRANCH`) when
no worker of the server runs it. The session registers with the server as a
client-driven worker (`fyai_session_adopt` with `driven`), and the server then
delivers the events of that branch to it. It reaches the sources as a member
does:

- The reply to `fyai_session_adopt` carries `sources`, the names of the
  generators attached to the root session. The server also makes the root the
  target of the MCP requests of the session (`conv_owner`).
- For each name the session adds a tunnel server. Its requests are
  `control_request` frames of subtype `mcp_message` on the registration
  connection; the server relays them to the root, which answers as it does for
  a member (section 6). The tools join the catalogue when the server is ready.
- When a generator attaches later, the server sends `fyai_sources` with its
  name to each client-driven session of the root, and the session adds the
  tunnel.
- If the registration connection is lost, a request of a tunnel fails with an
  error, and the session continues without the tools until it registers again.

At most one session runs a branch. A branch that a worker of the server runs
refuses a second registration, and the session that the user opened runs
without the tools and without the events of the source; the worker keeps both.

**Tests.** `serve_attach_session` (the session opened before the generator
attached) and `serve_attach_session_known` (opened after): the event arrives
in the session, which lists `mcp__slack__reply`; the model calls it and the
handler of the generator gets the bound arguments.

## 2. Goals and non-goals

Goals:

1. A generator that attaches is an event source in every respect: it gets the
   pipeline of the event core, so schema checks, principals, routes,
   decisions, conversations and bound actions all work unchanged.
2. One protocol. It is the MCP-shaped JSON-RPC that fyai already speaks to a
   source (`fyai/events` negotiation, `notifications/fyai/event`,
   `notifications/fyai/ack`), carried over the transport that sessions
   already use. A generator written against a started source needs no
   change but its transport.
3. The server stays stateless about events: it relays.
4. No new daemon, no new storage engine.

Non-goals: a message bus between generators, delivery to anything but fyai
sessions, a way for a generator to start sessions (a route does that).

## 3. What is reused

| Piece | Where it is | Use |
|---|---|---|
| Event core | `src/events/fyai_evcore.c` | The whole pipeline; the attach is another ops table. |
| The negotiation and wire | `fyai/events` of `doc/event-sources-sdd.md` | The methods and notifications are the same. |
| Server socket | `fyai_remote.c`, `fyai_remote_server.c` | The unix socket, peers, `fyai_hello`, and the authentication of `fyai_authenticate`. |
| HTTP and TLS | `fyai_remote_http.c`, `fyai_remote_tls.c` | The same frames over HTTPS, later. |
| MCP over a control channel | `fyai_claude_sdk.c` (`sdk_conv_mcp`), the `sdk` server type | A client that holds an MCP server talks to a session through control requests. An attached generator is that shape, with the session as the MCP client. |
| Relay without state | `remote_relay_*` in `fyai_remote_server.c` | `fyai_conv_mcp` and `fyai_event_ack` already pass between a member and an owner. |
| Delivery with an ack | `remote_deliver`, the inbox of the member | A conversation event of an attached source is committed to the inbox of its member's branch and then sent to the member as it is for any source; the member takes it once whether or not it ran (doc/event-durability-sdd.md, section 16). |

What is new is small: a peer role, one attach request, one envelope, a name
registry in the owner, and a client library.

## 4. Roles

- **Generator.** The program that makes events. It dials in.
- **Server.** The project server (`fyai serve`). It accepts the generator's
  connection, authenticates it, and relays. It holds no event state.
- **Owner.** The session at the server that runs the event sources of the
  project, the same owner as for conversations: any session that registered
  with the server and claimed the source name. The event core runs there.

Without a server there is no attach. A session that runs by itself may open
its own socket (`fyai --listen-sources PATH`, section 9) and then acts as
server and owner at once; the owner and the generator's peer are the same
process and the relay is a direct call.

## 5. Protocol

**Change at step 9 of `doc/mcp-modern-plan.md`** (plan §13.3). The frames of
this section do not change: `fyai_source_attach`, `fyai_source_mcp`,
`fyai_source_detach` and `fyai_source_close`. The MCP messages inside
`fyai_source_mcp` become modern MCP (2026-07-28) with the Events extension
`io.modelcontextprotocol/events`:

- the owner sends `server/discover`, `events/list`, `events/stream` and
  `tools/call` for bound actions;
- the generator answers them and sends `notifications/events/active`,
  `notifications/events/event`, `notifications/events/heartbeat`,
  `notifications/events/error` and `notifications/events/terminated` on the
  stream;
- the owner stores the cursor when it publishes and gives it back in the
  next `events/stream`. The acks, credits and `rejected` become the
  outcomes and credits of the delivery extension
  (`io.github.pantoniou.fyai/delivery`, plan §9.10), which the library
  declares;
- `ping` goes: `sources.NAME.ping` is replaced by `sources.NAME.heartbeat`,
  which the owner sends as `heartbeatMs`. Silence for three heartbeats
  detaches the source;
- the `cursor` of the attach answer becomes a mapping from the subscription
  key to its cursor (`doc/event-durability-sdd.md`, section 3.3).

### 5.1 Connection

The generator opens the socket of the server and sends the frames that every
client sends: `fyai_hello` with its features, and, over HTTP, the credential
that `fyai_authenticate` takes. Then it sends one request:

```json
{"type":"control_request","request_id":"1","request":{
  "subtype":"fyai_source_attach",
  "name":"slack",
  "project":"/path/to/project",
  "version":"1.0"}}
```

- `name` is the name of the source: the name that routes, principals,
  records and `/mcp` commands use for a started source. It follows the
  rules of an MCP server name.
- `project` selects the project at a server of several; absent, the project
  that the socket serves.

The server makes the peer a **source peer** (a new role beside pending,
watcher and client), finds the owner, and forwards the attach to it. The
owner answers in one of three ways:

- accepted: the `result` carries the same data that a started source learns
  at `initialize`: the capabilities of fyai (credits it may use, the cursor
  that fyai has for this name, `events` limits);
- refused, with a reason: the name is taken by a live source, there is no
  owner, the token does not allow the name;
- deferred: the owner does not run yet; the peer waits, up to a limit.

### 5.2 Envelope

After the attach the generator and the owner speak MCP JSON-RPC, each message
in a plain frame that the server relays, as it relays `fyai_conv_send` and
`fyai_event_ack` (section 1.1). The frame is not a control request, because
an MCP message has its own ids. The server names the source from the accepted
attach, whatever a frame says.

```json
{"type":"fyai_source_mcp","name":"slack",
 "message":{"jsonrpc":"2.0","method":"notifications/events/event",
            "params":{"eventId":"...","name":"message",
                      "timestamp":"2026-12-21T10:00:00Z","data":{},
                      "cursor":"...",
                      "_meta":{"io.modelcontextprotocol/subscriptionId":3}}}}
```

Both directions use it. The generator sends the answers of
`server/discover` and `events/list`, and the notifications of each
`events/stream`. The owner sends `server/discover`, `events/list`,
`events/stream`, `notifications/cancelled` to end a stream, and `tools/call`
for bound actions, the replies of the model. A started MCP source and an
attached one are therefore the same conversation in the same words.

### 5.3 Sequence

```mermaid
sequenceDiagram
    participant G as Generator
    participant S as Server (relay)
    participant O as Owner session
    G->>S: fyai_hello, (authenticate)
    G->>S: fyai_source_attach name=slack
    S->>O: attach request (peer id)
    O-->>S: accepted + branch, cursors per subscription key
    S-->>G: accepted
    O->>G: server/discover / events/list (via S)
    G-->>O: capabilities, event types
    O->>G: events/stream name, arguments, cursor, heartbeatMs
    G->>O: notifications/events/active
    G->>O: notifications/events/event (replay after cursor, then live)
    G->>O: notifications/events/heartbeat (cursor)
    O->>G: tools/call reply(...) (bound action)
    G-->>O: result
    Note over O: publish stores the cursor
    O->>G: notifications/io.github.pantoniou.fyai/outcome published (cursor, credits, branch)
    G--xS: connection closes
    S->>O: source detached
```

## 6. Owner side

The owner registers an **attached transport** in the event core: an
`fyai_evcore_ops` whose `ack`, `reject` and `handled` build the notification
and give it to the server for the peer, and whose `find` returns the source
while the peer is attached. Credits, kinds, the seen ring, the cursor,
principals, routes and records are the core's, as for any source.

A name registry in the owner holds every source by name, started or attached.
**First claim wins**: a second attach with the name of a live source is
refused. A configured source of the same name (a `mcp_servers.NAME` entry
that is not attached) is not started while an attach holds the name, as the
controller rule of conversations already does, and starts when the attach
ends if its configuration allows.

The server picks the owner by the same rule as for conversations: the session
that runs the sources of the project. If the owner ends, the attach request
fails or waits, as section 5.1 says; a source that attached to an owner that
ends is detached (section 7).

## 7. Lifetime and the cursor

The generator is not fyai's child, so the connection can drop without the
generator knowing, and the owner can restart without the generator knowing.

- **Detach.** When the peer closes, the server tells the owner. Events that
  were acknowledged stay delivered. Events that the owner accepted but has not
  published keep their ack for the **grace period** (default 5 minutes).
  Then they are published and the ack is dropped, or, if the generator comes
  back in time, delivered to it. (Built as step 2: see 1.2. A late ack is
  counted and moves the cursor, which the generator learns when it attaches
  again; it is not sent to a generator that went.)
- **Cursor per name.** The owner remembers the cursor of every attached name
  for the grace period in memory and in the root of its branch after it
  (section 1.2), so a
  reconnecting generator learns where fyai got to and resends the rest. The
  seen ring covers a resend of what fyai has. This is the at-least-once of
  the handshake, with the attach as another way to start it.
- **Restart of the owner.** The generator sees its connection close, and
  reattaches (the client library does so with the backoff of section 10).
  The conversation records survive in the branches as before.
- **Heartbeat.** The `ping` of the extension, answered by the generator,
  tells the owner that the generator is up, and over HTTP the connection
  keep-alive does. A generator that does not answer is detached.

## 8. Trust and authentication

- **Unix socket.** The file permissions of the socket decide who may attach,
  as they decide who may run a session. A generator that attaches is trusted
  to claim the names that the project's configuration lets an attach claim
  (section 9); `principals` and `trust` of the source decide what its events
  may do, as for a started source.
- **HTTPS.** The token of `fyai_authenticate` identifies the generator. A
  **source token** names the source names it may claim and the **highest
  trust** its events may take (`owner`, `known`, `anyone`). The owner clamps
  every event's trust to that ceiling, so a remote generator cannot raise its
  own authority by naming a principal that the source's config trusts.
  Tokens are created and revoked with a `fyai source token` command and held
  as hashes, never in the clear.
- **Never trusted:** the generator's `name` alone, a principal it names
  without a mapping in `principals`, and the render template of a kind (it is
  for display; the pipeline treats it as data).

## 9. Configuration

```yaml
sources:
  slack:
    principals:
      U0BKV94G3K3: owner
    trust: anyone
    route:
      - when: {properties: {kind: {const: message}}}
        do: {wake: branch-per-conversation, from: template}
    grace: 300              # seconds a detached source keeps its cursor
```

- The entry gives the `principals`, `trust` and `route` of the source, as
  `mcp/servers/NAME` does for a started one. Routes and principals are in
  force before the generator connects (section 1.4). The old form, an entry of
  `mcp/servers` with `attach: true`, still works and is deprecated.
- A name that has no entry may attach if the configuration sets
  `sources_attach: any`; the default is `listed`. Any such source has the
  trust ceiling of its token, or `anyone` on a socket.
- `fyai --listen-sources PATH` opens a socket for a session that runs without
  a server (section 4).
- At step 9 of `doc/mcp-modern-plan.md`, the key `ping` of an entry is
  replaced by `heartbeat` (seconds, default 30): the owner sends it as
  `heartbeatMs` of `events/stream`. A configuration that still has `ping`
  gets an error that names the new key.

## 10. The client library

A generator should not write the framing by hand. A small library, Python
first because the Slack source is Python, does:

- connect (unix socket, later HTTPS), `fyai_hello`, `fyai_source_attach`;
- answer `initialize`, `fyai/events/list` and `ping`;
- `send(kind, id, data)` that respects credits, with a bounded queue;
- the callback for acks (cursor, credits, `branch`, rejections with their
  reasons);
- the callback for a bound action's tool call;
- reconnect with backoff (500 ms doubling to 30 s, as a started source is
  restarted), resending what has not been acknowledged after the cursor.

The MCP server of a started source and an attached generator then differ in a
line of setup, and a source can run either way from the same code.

`python/fyai_source.py`
speaks the Events extension:

- it answers `server/discover`, `events/list` and `events/stream`;
- `send(kind, id, data, cursor=None)` keeps its signature;
- it keeps a replay ring of the last `history` events (default 1024). An
  `events/stream` with a cursor replays the events after it; a cursor older
  than the ring gives `truncated: true`;
- it declares the delivery extension with `credits: true`. An event leaves
  the ring at its terminal outcome, or when a stream cursor passes it, and
  it is sent only while the subscription has credit;
- `QueueFull` is raised when the ring is full of events with no terminal
  outcome;
- the `Ack` class becomes `Outcome`, and `on_ack` becomes `on_outcome`.

## 11. Over HTTP

The frames are those of the socket. The generator connects to the server's
HTTP endpoint that sessions already use for remote clients
(`fyai_remote_http.c`), authenticates, and opens the stream. The server maps
the stream to a source peer exactly as for the socket. TLS is the existing
configuration of the server. Nothing in sections 5 to 7 depends on the
transport; what differs is section 8 (the token and its ceiling) and the
heartbeat.

## 12. Tests

Hermetic, with a mock generator over a socket pair:

- attach, negotiate, event, ack, the cursor in the ack;
- a refused duplicate name, and a refused name that the config does not list;
- a rejected event (schema, credit) arrives as `rejected` with the reason;
- a route that drops, a route that wakes a conversation, a bound action's
  `tools/call` back to the generator;
- detach and reattach inside and outside the grace period: no loss, no
  duplicate;
- owner restart: the generator reattaches with the same name;
- a token ceiling clamps the trust of an event (HTTP, with a stub).

## 13. Work, in order

1. The source peer role and `fyai_source_attach`, relayed to the owner, over
   the unix socket, with the attached ops table and the name registry.
   Test with a mock generator.
2. Detach, the grace period and the cursor per name.
3. The `sources:` configuration, and `--listen-sources`. Built, section 1.4.
4. The Python client library, and the Slack source moved to it (the file
   that `fyai/slack-source.py` is today). Built, section 1.3.
5. HTTPS, tokens, the trust ceiling, `fyai source token`.
6. The inner MCP messages move to the Events extension, `ping` to
   `heartbeat`, and the attach cursor to a mapping per subscription key, with
   the library and the mocks (`tests/mock/mock_attach_*.py`). This is step 9
   of `doc/mcp-modern-plan.md`.

## 14. Open questions

- **Several owners.** If two sessions at one server could run sources, the
  registry is per owner. "First owner wins" gives one owner per name, but the
  name registry could live in the server (a name table, not event state).
  The first version keeps it in the owner.
- **Attach without an owner.** A generator might attach to a server that has
  no owner yet and wait. The wait limit of section 5.1 is a guess.
- **Backpressure over HTTP.** Credits cover the flow of events; a slow
  consumer of acks over HTTP may need the stream's own flow control.
- **Several generators for one name.** Not allowed in the first version. A
  fan-in (a pool of workers) would be a separate feature.
