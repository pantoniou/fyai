# Plan: MCP 2026-07-28, the Events extension and channels

- **Project:** pantoniou/fyai
- **Status:** Built, with the deviations listed in the sections at the end.
- **Replaces:** the `fyai/events` extension (`doc/event-sources-sdd.md`,
  "Legacy wire").
- **References** (fetched 2026-12-21):
  - MCP versioning: <https://modelcontextprotocol.io/specification/versioning>
  - Changelogs: <https://modelcontextprotocol.io/specification/2025-06-18/changelog>,
    <https://modelcontextprotocol.io/specification/2025-11-25/changelog>,
    <https://modelcontextprotocol.io/specification/2026-07-28/changelog>
  - Dual-era rules:
    <https://modelcontextprotocol.io/specification/2026-07-28/basic/versioning>
  - Streamable HTTP:
    <https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/streamable-http>
  - MRTR: <https://modelcontextprotocol.io/specification/2026-07-28/basic/patterns/mrtr>
  - Subscriptions:
    <https://modelcontextprotocol.io/specification/2026-07-28/basic/patterns/subscriptions>
  - Tasks extension: <https://github.com/modelcontextprotocol/ext-tasks>
  - Events extension (SEP-3415): <https://modelcontextprotocol.io/extensions/events/overview>,
    <https://github.com/modelcontextprotocol/ext-events>
  - Authorization:
    <https://modelcontextprotocol.io/specification/2026-07-28/basic/authorization/index>
  - Claude Code channels: <https://code.claude.com/docs/en/channels-reference>,
    <https://code.claude.com/docs/en/mcp>

## 1. Decisions

| Topic | Decision |
|---|---|
| Protocol revisions | Dual-era client. Try **2026-07-28** ("modern") first. Fall back to the `initialize` handshake ("legacy") with 2025-11-25, and accept 2025-06-18, 2025-03-26 and 2024-11-05 from the server. |
| Legacy HTTP+SSE transport (2024-11-05 `endpoint` event) | Not supported. It is deprecated in 2026-07-28. |
| Push mechanism | **`io.modelcontextprotocol/events`** (SEP-3415), in `push` and `poll` delivery. `webhook` delivery is not in this plan. |
| Claude Code channels | Accepted as an inbound adapter: a legacy-era server with `experimental["claude/channel"]` becomes a source with one event type, `channel`. The permission relay is not in this plan. |
| `fyai/events` | Hard switch. At the end of the series, no code sends, accepts or documents it. Our own servers (`fyai source lines`, `fyai source decide`, attached sources, `python/fyai_source.py`) change in the same series. |
| Feedback to fyai-aware sources | A small vendor extension beside Events, **`io.github.pantoniou.fyai/delivery`** (section 9.10): outcome notifications (`published`, `answered`, `dropped`, `rejected`, `duplicate`) and optional credits. Standard servers do not see it. |
| Sampling | Not offered. It is deprecated in 2026-07-28 (SEP-2577). The item "Requests from the source" of `doc/event-sources-sdd.md` is cancelled. |
| Also in scope | MRTR with elicitation (form and URL) and roots; `subscriptions/listen` and `list_changed`; the tasks extension; progress and cancellation; rich tool results; the 2026-07-28 authorization rules. |

"MCP 2.0" is not a name that the specification uses. Revision dates stay the
version strings. The redesign that has that name in talk is 2026-07-28, which
is the current revision. The next revision is planned for 2027-03-30. It is
not a target of this plan.

### 1.1 Why Events, and not channels only

| | Claude channels | `io.modelcontextprotocol/events` |
|---|---|---|
| Status | Research preview, Claude Code only | SEP Final, extension Beta, client in Claude Code behind a flag |
| Protocol era | Legacy only; Claude Code does not register a channel on 2026-07-28 | Modern only (requires 2026-07-28) |
| Typing | `content` string, `meta` string map | `payloadSchema` per event type |
| Identity and replay | None | `eventId`, `cursor`, `maxAgeMs`, `truncated` |
| Delivery | Fire and forget, no ack | At least once with a durable cursor |
| Health | None | `heartbeatMs` on `events/stream` |

The Events extension keeps the properties that `fyai/events` was made for
(typed kinds, ids, cursors, at-least-once delivery). Channels have none of
them. The adapter is cheap, so channel servers also work unchanged.

## 2. What is lost from `fyai/events`, and the replacements

| `fyai/events` | Replacement |
|---|---|
| `experimental["fyai/events"]` with `version`, `credits`, `cursor` in `initialize` | `extensions["io.modelcontextprotocol/events"]` in the per-request client capabilities and in `server/discover`. The cursor is an argument of each `events/stream` or `events/poll`. |
| `fyai/events/list` → `{kinds}` | `events/list` → `{events: [{name, description, delivery, inputSchema, payloadSchema, _meta}]}` |
| Kind fields `principal`, `conversation`, `actions`, `render`, `durable`, `stale`, `max_age` | `_meta["io.github.pantoniou.fyai/kind"]` of the event type, merged with `mcp/servers/NAME/events/kinds/TYPE` of the configuration. The configuration wins. |
| `notifications/fyai/event {kind, id, cursor, data, decision}` | `notifications/events/event {eventId, name, timestamp, data, cursor, _meta}`. A decision of `fyai source decide` goes in `_meta["io.github.pantoniou.fyai/decision"]`. |
| `notifications/fyai/events/list_changed` | `notifications/events/list_changed`, received through `subscriptions/listen` with `eventsListChanged: true` |
| `notifications/fyai/ack` (published), with `cursor` and `branch` | fyai stores the cursor in the branch store when it publishes the turn, and gives it back on the next `events/stream`. A source with the delivery extension also gets the outcome `published` with `cursor` and `branch` (section 9.10). |
| `credits` (flow control) | A client-side window: `mcp/servers/NAME/events/window` (default 16), section 9.5. A source with the delivery extension and `credits: true` gets credits instead, and the window then causes no replay (section 9.10). |
| `notifications/fyai/ack` with `dropped`, `answered`, `reason: expired` | The outcomes `dropped` (with `reason`: `route`, `decider` or `expired`) and `answered` of the delivery extension. A source without the extension learns only of bound-action calls. |
| `notifications/fyai/rejected` | The outcome `rejected` with `problems` of the delivery extension. Without it, fyai only shows a diagnostic. |
| `ping` for health (attached sources) | `heartbeatMs` on `events/stream`. A stream that is silent for 3 × `heartbeatMs` is dead. |
| `fyai source lines --cursor-file` | Removed. The client gives the cursor. |

## 3. Glossary

- **Era**: modern (2026-07-28 and later) or legacy (2025-11-25 and earlier).
- **Request meta**: the `_meta` keys that every modern request carries:
  `io.modelcontextprotocol/protocolVersion`,
  `io.modelcontextprotocol/clientCapabilities`,
  `io.modelcontextprotocol/clientInfo`.
- **Stream request**: a request whose answer comes after a series of
  notifications that belong to it: `events/stream`, `subscriptions/listen`,
  and any request with a `progressToken`.
- **Subscription**: one `events/stream` (or one poll loop) for a pair
  (event type name, arguments).
- **Subscription key**: `NAME` when the arguments are `{}`, else
  `NAME#` + the first 12 hex digits of SHA-256 of the canonical JSON of the
  arguments (keys sorted, no white space).
- **fyai vendor prefix**: `io.github.pantoniou.fyai`. It is used for
  `_meta` keys only. See section 16, question 1.

## 4. Target behaviour of the client

### 4.1 Era selection

Configuration: `mcp/protocol` and `mcp/servers/NAME/protocol`, one of
`auto` (default), `modern`, `legacy`.

The supported versions are compiled in (`lib/libfymcp/fyai_mcp_proto.h`):

```c
static const char *const mcp_modern_versions[] = { "2026-07-28", NULL };
static const char *const mcp_legacy_versions[] = {
	"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", NULL };
```

With `auto`, the probe runs in the startup state `MCP_SU_PROBE`, before
`MCP_SU_INIT`:

**stdio and tunnel**

1. Send `server/discover` with the request meta of `2026-07-28`.
2. A result with `supportedVersions` gives the modern era. Use the newest
   version that both sides support. If there is none, the server fails with
   "no common protocol version".
3. An error `-32022` gives the modern era. Use the newest version from
   `error.data.supported` that fyai supports, and send `server/discover`
   again. Never fall back after `-32022`.
4. Any other error gives the legacy era. Legacy servers answer
   `-32601`, `-32600` or `-32602`; the code does not key on one of them.
5. No answer within `mcp/probe_timeout` (default 5 s) gives the legacy era.
6. The process ends during the probe: start it once more, with the legacy
   era, and do not probe again in this invocation.

**Streamable HTTP**

1. POST `server/discover` with the modern headers (section 4.3).
2. HTTP 200 with a discover result gives the modern era.
3. HTTP 400 with a JSON-RPC error body whose code is `-32020`, `-32021` or
   `-32022` gives the modern era. `-32022` is handled as for stdio. The
   other two are a fyai bug: the server fails and the diagnostic quotes
   the error.
4. HTTP 400, 404 or 405 with an empty body, a body that is not JSON-RPC, or
   another error code gives the legacy era.
5. HTTP 401 runs OAuth (section 11) and then repeats the probe. HTTP 401
   does not decide the era.

The legacy path sends `initialize` with `protocolVersion: "2025-11-25"`.
If the server answers with a version that is not in
`mcp_legacy_versions`, the server fails with "unsupported protocol version
V". This replaces the code that accepts any version
(`fyai_mcp.c:3127-3136`, `:4716-4723`).

`modern` skips the probe and fails on a legacy answer. `legacy` skips the
probe.

**No era cache.** The era of a server is not stored. Each invocation
probes again, because fyai keeps no state outside the arena. A user who
wants to skip the probe sets `protocol: modern` or `protocol: legacy` for
the server. A request that fails in a way that contradicts the era found
by the probe (a modern request that gets a legacy error, or a legacy
request that gets `-32022`) runs the probe again once.

### 4.2 Modern requests

`mcp_request_params(struct fyai_mcp_ctx *c, struct fy_generic_builder *gb,
const char *method, fy_generic params)` is the only place that builds
the params of a request to a server. In the modern era it adds:

```json
{"_meta": {
  "io.modelcontextprotocol/protocolVersion": "2026-07-28",
  "io.modelcontextprotocol/clientCapabilities": { ... section 4.4 ... },
  "io.modelcontextprotocol/clientInfo": {"name": "fyai", "version": "VERSION"}
}}
```

- With `logging/mcp` on, it also adds
  `"io.modelcontextprotocol/logLevel": "info"`, and
  `notifications/message` lines go to the mcp log. Without it, the key is
  not sent, so a server must not log to fyai.
- `progressToken` (section 6.3) also goes in this `_meta`.
- The legacy era adds only `progressToken`.

Results:

- A missing `resultType` is `"complete"`.
- `"input_required"` goes to MRTR (section 5.2).
- `"task"` goes to tasks (section 8).
- Any other value fails the request with "unknown resultType".
- `ttlMs` and `cacheScope` are read and ignored in this plan (section 15).
- `result._meta["io.modelcontextprotocol/serverInfo"]` updates the stored
  server info.

Errors:

- `-32002` and `-32602` from `resources/read` both mean "resource not
  found".
- `-32021` carries `data.requiredCapabilities`. It fails the call with a
  message that names the missing capabilities.

### 4.3 Modern HTTP

Headers on every POST (`mcp_http_add_headers`, `fyai_mcp.c:365`):

| Header | Value |
|---|---|
| `MCP-Protocol-Version` | the negotiated version; it must equal the `_meta` value |
| `Mcp-Method` | the method |
| `Mcp-Name` | `params.name` for `tools/call` and `prompts/get`; `params.uri` for `resources/read`; `params.taskId` for `tasks/*` |
| `Mcp-Param-{Name}` | for each `tools/call` argument whose property schema has `x-mcp-header: "{Name}"` |
| `Authorization` | as now |

- A header value that is not printable ASCII (0x20-0x7E), or that has
  leading or trailing white space, is sent as `=?base64?` + base64 of its
  UTF-8 bytes + `?=`.
- At `tools/list`, a tool whose `x-mcp-header` annotations are not valid is
  dropped with a warning. Not valid means: the name is not an HTTP token,
  it appears twice (case-insensitive), or it is on a property that is not
  a primitive type.
- The modern era sends no `Mcp-Session-Id`, no GET and no DELETE.
  `mcp_delete_session_begin` (`:4968`) and the 404 session recovery
  (`FYAIMCS_RECOVER_*`, `:4714-4764`) run only in the legacy era.
- On HTTP 400 with `-32020` (header mismatch), the request fails. It is not
  retried; it is a fyai bug.

### 4.4 Client capabilities

Built by `mcp_client_capabilities()` (`fyai_mcp.c:966`), per era:

```json
{
  "elicitation": {"form": {}, "url": {}},
  "roots": {},
  "extensions": {
    "io.modelcontextprotocol/events": {},
    "io.modelcontextprotocol/tasks": {}
  }
}
```

- `elicitation` is left out when `mcp/servers/NAME/elicitation` is
  `decline`, and in a session that cannot ask the user (section 5.3).
- `roots` is left out when `mcp/servers/NAME/roots` is `none`.
- `extensions` is sent only in the modern era. `events` is sent only when
  the server entry has `events` on. `tasks` is sent unless `tasks: false`.
- `sampling` is never sent.
- The legacy era sends `elicitation` and `roots` in `initialize`. It sends
  no `extensions` and no `experimental`.

### 4.5 Server capabilities and instructions

The client stores `capabilities`, `serverInfo` and `instructions` of the
discover result (modern) or the `initialize` result (legacy) in
`struct fyai_mcp_ctx`. It uses:

- `tools`: required for `tools/list`.
- `tools.listChanged`, `resources.listChanged`, `prompts.listChanged`:
  section 6.1.
- `resources`: as now.
- `extensions["io.modelcontextprotocol/events"]` (modern): the server is a
  source. `listChanged` asks for `eventsListChanged`.
- `extensions["io.modelcontextprotocol/tasks"]` (modern): section 8.
- `experimental["claude/channel"]` (legacy): section 10.

`instructions` becomes part of the system context of a request that offers
tools of that server. It is capped at 4096 bytes, and fyai frames it as
data:

```text
<mcp-instructions server="NAME">
...text with "</" written as "<\/"...
</mcp-instructions>
```

A deferred catalogue (`tool_search`) gives the instructions with the first
search result of that server instead.

## 5. Elicitation and roots

### 5.1 Legacy era: server requests

`mcp_serve()` (`fyai_mcp.c:1835`) answers:

- `roots/list` → `{"roots": [{"uri": "file:///PROJECT", "name": "PROJECT-BASENAME"}]}`.
  `PROJECT` is the project root of the arena. With
  `roots: [PATH, ...]` it lists those paths. A path outside the project
  is refused at configuration time.
- `elicitation/create` with `mode` absent or `"form"` → section 5.3.
- `elicitation/create` with `mode: "url"` → section 5.4.
- `notifications/elicitation/complete {elicitationId}` → ends the wait of
  section 5.4.
- `sampling/createMessage` → `-32601`, as now.

To receive these requests over HTTP, the legacy client opens the GET stream
for a server that declares `tools.listChanged` or `resources.listChanged`
(step 6), and for event sources. It is not opened for every server, because
an unused GET costs a connection per server (`mcp_stream_listen`). HTTP 405 on the GET is normal and gives no warning. POST answers
that are SSE are read incrementally (section 7.1), so a request that the
server sends before the answer of a `tools/call` is served while the call
waits.

### 5.2 Modern era: MRTR

A `tools/call`, `resources/read` or `prompts/get` that returns
`resultType: "input_required"`:

```json
{"resultType": "input_required",
 "inputRequests": {"K": {"method": "elicitation/create", "params": {...}}},
 "requestState": "opaque"}
```

1. Each entry of `inputRequests` goes to the responder of its method: the
   same functions that section 5.1 uses (`mcp_answer_roots`,
   `mcp_answer_elicit`). A method that fyai did not declare gets
   `{"error": {"code": -32601, "message": "not supported"}}`.
2. When all entries are answered, fyai sends the original request again
   with a **new JSON-RPC id**, the original params, and
   `inputResponses: {"K": RESULT, ...}`. If the result had
   `requestState`, it is copied byte for byte.
3. A call that needs more than `mcp/mrtr_rounds` rounds (default 8) fails
   with "too many input rounds".
4. The time of the call does not include the time spent waiting for the
   user. The deadline is suspended during step 1.

This is a sub-state of the call state machine:
`FYAIMCS_INPUT` → `FYAIMCS_SUBMIT`, beside `FYAIMCS_RECOVER_*`.

### 5.3 Form elicitation

- The question goes to the user through the asks component
  (`src/tools/fyai_asks.c`), as `ask_user` does.
- The form is made from `requestedSchema`: flat object properties of type
  `string` (with `format`, `enum`, `oneOf` titled enums), `number`,
  `integer` and `boolean`, with `default`.
- The answer is `{"action": "accept", "content": {...}}`,
  `{"action": "decline"}` or `{"action": "cancel"}`.
- The content is checked with `fyai_schema_validate()` against
  `requestedSchema` before it is sent.
- The dialog names the server: "MCP server NAME asks:". The text of the
  server is data. The model does not see the request and does not answer
  it.
- **Who answers.** The root session of an interactive terminal or of a
  served session asks the user. A sub-agent, `fyai -p`, and a session with
  `elicitation: decline` answer `{"action": "decline"}` and show a
  diagnostic. In the modern era, such a session does not declare the
  capability, so the server can fail the call with `-32021`.

### 5.4 URL elicitation

- fyai shows the URL, its host in bold, and asks the user for consent to
  open it. On consent, it opens the browser with the existing helper of
  MCP OAuth. Without `allow_browser`, it shows the URL for the user to
  open.
- The answer is `{"action": "accept"}` after consent, or `decline` or
  `cancel`.
- Legacy: after `accept`, the call waits for
  `notifications/elicitation/complete` or for the call deadline. In the
  modern era there is no such notification. The server learns the outcome
  from its own `requestState`.
- Legacy error `-32042` (`URLElicitationRequiredError`): its
  `data.elicitations` are run as URL elicitations, and the call is sent
  again once.
- fyai does not open URLs of schemes other than `https`, or `http` to a
  loopback host.

## 6. Change notifications, progress, cancellation

### 6.1 `list_changed`

**Modern.** After discovery, if the server declares any of
`tools.listChanged`, `resources.listChanged`, `prompts.listChanged`, or
the events extension with `listChanged`, fyai sends one stream request:

```json
{"method": "subscriptions/listen", "params": {
  "_meta": {...request meta...},
  "notifications": {"toolsListChanged": true, "resourcesListChanged": true,
                    "eventsListChanged": true}}}
```

- Only the flags that the server declared are sent.
- `notifications/subscriptions/acknowledged` marks the subscription live.
- Notifications on it carry
  `_meta["io.modelcontextprotocol/subscriptionId"]`, which is the JSON-RPC
  id of the listen request.
- Task ids are added in section 8.
- If the stream ends with a `complete` result or a transport error, it is
  sent again after the stream backoff of `fyai_jsonrpc.c:43-47`.
- On stdio, at teardown, fyai sends
  `notifications/cancelled {requestId}`.

**Legacy.** Notifications come on the GET stream or on stdio.

**Both eras:**

| Notification | Action |
|---|---|
| `notifications/tools/list_changed` | List tools again (all pages), rebuild the catalogue, `fyai_mcp_publish_tools()`, rebuild the request state as at the end of a source startup. A call to a tool that went away fails with "tool NAME is gone". |
| `notifications/resources/list_changed` | Mark the resource list stale. |
| `notifications/prompts/list_changed` | Ignored; prompts are not used. |
| `notifications/events/list_changed` | List event types again (section 9.3). |

A change during a model turn takes effect at the next model request.

### 6.2 Resource subscriptions

Not used. `mcp_resource` reads on demand. `resourceSubscriptions` is not
sent.

### 6.3 Progress

- Every `tools/call` carries `_meta.progressToken`, set to
  `"fyai-" + the JSON-RPC id`.
- `notifications/progress {progressToken, progress, total?, message?}`
  updates the status line of the tool job: `NAME: message (progress/total)`.
- Progress does not extend the deadline. Section 8 handles long calls.
- Over HTTP, progress arrives on the SSE answer of the POST, so it needs
  section 7.1.

### 6.4 Cancellation

`fyai_mcp_call_cancel()` (`fyai_mcp.c:4844`):

| Transport | Action |
|---|---|
| stdio, tunnel | Send `notifications/cancelled {"requestId": ID, "reason": "cancelled by the user"}`, then complete the request locally. |
| HTTP, modern | Abort the transfer. Closing the SSE answer is the cancellation. |
| HTTP, legacy | POST `notifications/cancelled`, then abort the transfer. |
| A task (section 8) | `tasks/cancel {taskId}` before the above. |

## 7. Transport groundwork (`src/net/fyai_jsonrpc.c`)

### 7.1 Incremental SSE answers to a POST

Today `jsonrpc_http_sse_answer` (`:1241-1270`) reads the whole body, then
parses it. The change:

- Feed the curl write callback of a POST into the SSE parser of the GET
  stream (`jsonrpc_stream_open`, `:1612`). Both use one parser.
- Each complete message is dispatched at once: a notification or a request
  goes to the serve function of the connection, and the answer whose `id`
  matches completes the request.
- A body that is `application/json` keeps the current path.

### 7.2 Stream requests

```c
typedef void (*jsonrpc_stream_fn)(struct jsonrpc_request *req,
				  fy_generic message, void *userdata);

struct jsonrpc_request *
jsonrpc_request_submit_stream(struct jsonrpc_conn *conn, const char *method,
			      fy_generic params, jsonrpc_stream_fn on_message,
			      jsonrpc_complete_fn done, void *userdata);
```

- A stream request has no timeout. Its owner watches heartbeats.
- `on_message` gets each notification that belongs to the request:
  - HTTP: every notification on the SSE answer of its POST.
  - stdio and tunnel: every notification whose
    `params._meta["io.modelcontextprotocol/subscriptionId"]` equals the id
    of the request, or whose `params.progressToken` is the token of the
    request.
- Other notifications go to the serve function, as now.
- `jsonrpc_request_cancel()` on a stream request sends
  `notifications/cancelled` on stdio and tunnel, and aborts the transfer
  on HTTP.
- A legacy notification without a subscription id (stdio) goes to the
  serve function.

### 7.3 Per-request headers

`jsonrpc_conn_http` hooks (`fyai_mcp.c:3687-3697`) get the method and the
params of the request, so that `mcp_http_add_headers` can add `Mcp-Method`,
`Mcp-Name` and `Mcp-Param-*`. The hook signature gains
`const char *method, fy_generic params`.

### 7.4 Session-less GET and Last-Event-ID

`Last-Event-ID` and SSE `id:` stay for legacy GET streams. The modern era
opens no GET stream.

## 8. Tasks (`io.modelcontextprotocol/tasks`, modern only)

When fyai declares the extension and the server declares it in
`server/discover`, a `tools/call` can return:

```json
{"resultType": "task", "taskId": "T", "status": "working",
 "statusMessage": "...", "createdAt": "...", "lastUpdatedAt": "...",
 "ttlMs": 60000, "pollIntervalMs": 5000}
```

The call enters `FYAIMCS_TASK`:

1. Add `T` to the `taskIds` of the `subscriptions/listen` stream (send it
   again with the new filter). `notifications/tasks {taskId, status, ...}`
   triggers an immediate poll.
2. Poll `tasks/get {taskId}` every `pollIntervalMs`, clamped to
   [500 ms, 30 s]. Use the notification when it comes first.
3. `status` and the action:

| `status` | Action |
|---|---|
| `working` | Update the status line with `statusMessage`. |
| `input_required` | Answer `inputRequests` with the responders of section 5, then `tasks/update {taskId, inputResponses}`. |
| `completed` | `result` is the tool result (section 12). |
| `failed` | `error` fails the call. |
| `cancelled` | The call fails with "cancelled by the server". |

4. The deadline of a task call is the deadline of the tool job, not
   `mcp/timeout`. `mcp/timeout` applies to each `tasks/get`.
5. Cancel: `tasks/cancel {taskId}` (section 6.4).
6. `-32602` on `tasks/get` (unknown or expired task) fails the call with
   "task T expired".

Tasks of the 2025-11-25 legacy experimental form (`params.task`,
`tasks/result`) are not supported. fyai does not declare them.

## 9. Events (`io.modelcontextprotocol/events`)

### 9.1 Negotiation

A server entry with `events` on, in the modern era, puts
`"io.modelcontextprotocol/events": {}` in `clientCapabilities.extensions`.
The server is a source when its `server/discover` has
`capabilities.extensions["io.modelcontextprotocol/events"]`. Otherwise:

- the server is a tool server only;
- a warning says "NAME offers no events";
- no `events/*` request is ever sent to it.

A legacy-era server with `events` on gets the same warning, unless it is a
channel (section 10).

### 9.2 Event types

`events/list` is paginated with `cursor` and `nextCursor`, as now. Each
entry:

```json
{"name": "message",
 "description": "A Slack message addressed to the bot",
 "delivery": ["push", "poll"],
 "inputSchema": {"type": "object", "properties": {}},
 "payloadSchema": {"type": "object", "required": ["user", "channel", "ts", "text"],
                   "properties": {"user": {"type": "string"}, "...": {}}},
 "_meta": {"io.github.pantoniou.fyai/kind": {
   "principal": "/user",
   "conversation": ["/channel", "/thread_ts"],
   "actions": {"reply": {"bind": {"channel": "/channel", "thread_ts": "/ts"}}},
   "render": {"title": "{user} in {channel}", "text": "text"},
   "stale": 600}}}
```

- `name` follows the rule of the old kind name (`fyai_evcore_word_valid`,
  64 bytes) and may also contain `.`. Event names such as
  `email.received` are common.
- `payloadSchema` takes the place of the kind `schema`. A missing
  `payloadSchema` is `true`.
- The kind extras are `_meta["io.github.pantoniou.fyai/kind"]`, merged
  with `mcp/servers/NAME/events/kinds/NAME` (the configuration wins, key
  by key). A third-party server knows nothing of fyai, so the
  configuration is how a user adds a principal, a conversation, actions or
  a render to its types.
- In `struct fyai_evcore`, a kind gets two more fields: `delivery` (a bit
  set) and `input_schema`.

### 9.3 Subscriptions

Which subscriptions start:

- `events: true`: one subscription with `arguments: {}` for each event type
  whose `inputSchema` accepts `{}` (checked with `fyai_schema_validate`).
  Other types are listed, not subscribed, with an info line that names
  them.
- `events: {subscribe: [{name: N, arguments: {...}}, ...]}`: exactly these.
  An unknown name or arguments that fail `inputSchema` fail the source with
  a diagnostic.
- `notifications/events/list_changed`: list again. Stop subscriptions whose
  type went away, and start the ones that the rule above now selects.

Delivery mode, per subscription, from `events/delivery`:

- `auto` (default): `push` if the type offers it, else `poll`.
- `push` or `poll`: that mode. A type that does not offer it fails the
  subscription.

Each subscription is a `struct mcp_events_sub` on the connection:

```c
struct mcp_events_sub {
	struct mcp_events_sub *next;
	char *key;			/* subscription key, section 3 */
	char *name;
	fy_generic arguments;
	enum { MCP_SUB_PUSH, MCP_SUB_POLL } mode;
	struct jsonrpc_request *req;	/* the events/stream, or the poll */
	char *cursor_stored;		/* cursor of the newest published event */
	char *cursor_seen;		/* cursor of the newest received event */
	unsigned int in_flight;		/* received, not yet published */
	long long heartbeat_ms;
	struct fyai_event_timer *silence;
	bool paused;
};
```

### 9.4 Push

```json
{"method": "events/stream", "params": {
  "_meta": {...request meta...},
  "name": "message", "arguments": {},
  "cursor": "1700000000.000100",
  "maxAgeMs": 300000,
  "heartbeatMs": 30000}}
```

- `cursor` is the stored cursor of the subscription key (section 9.6), or
  `null` on the first start.
- `maxAgeMs` is `events/max_age` in milliseconds. It is sent only with a
  `null` cursor.
- `heartbeatMs` is `events/heartbeat` (default 30 s).

The notifications that belong to the stream (section 7.2), and the action
for each:

| Notification | Action |
|---|---|
| `notifications/events/active {cursor, truncated, heartbeatMs}` | The subscription is live. Use the `heartbeatMs` of the server. `truncated: true` gives a warning "NAME/TYPE: events were lost before CURSOR". |
| `notifications/events/event {eventId, name, timestamp, data, cursor, _meta}` | `fyai_evcore_receive()`, section 9.7. |
| `notifications/events/heartbeat {cursor}` | Restart the silence timer. If no event is in flight, the cursor becomes `cursor_seen`, and it is stored at the next publish. |
| `notifications/events/error {code, message}` | Warning. The stream stays. |
| `notifications/events/terminated {reason}` | The stream ended. Start it again after the stream backoff. |

- **Silence.** No message for 3 × `heartbeatMs` ends the subscription
  as dead. On stdio, the source is restarted
  (`mcp_source_restart_schedule`, `:3394`); this replaces `ping` as health.
  Over HTTP or a tunnel, the stream is sent again.
- The end of the stream request (a result, or a transport error) starts
  it again after the stream backoff, with the stored cursor.

### 9.5 Window (flow control)

`events/window` (default 16) bounds `in_flight` per subscription.

- **Push.** When `in_flight` reaches the window, fyai cancels the stream
  (section 6.4) and marks it `paused`. Events that come before the cancel
  takes effect are kept: they are delivered, and they are not counted
  against the window again. After the next publish lowers `in_flight`
  below window/2, the stream is sent again with the stored cursor. The
  server sends the events after that cursor again, and the id ring
  (`fyai_evcore_seen`) drops the ones that fyai already has.
- **Poll.** `events/poll {name, arguments, cursor, maxEvents: window -
  in_flight}`. The next poll is at `nextPollMs` of the answer, clamped to
  [1 s, 5 min], or at once when `hasMore` is true and the window has room.
  A poll is not sent while the window is full.
- `/source pause NAME` cancels every stream of the source, or stops the
  poll timer. `resume` restarts them.

### 9.6 Cursor storage

The branch-store member `cursor` (`doc/event-durability-sdd.md` §3.3)
changes from `source → string` to `source → {subscription key → string}`.

- `fyai_inbox_cursor(ctx, source)` becomes
  `fyai_inbox_cursor(ctx, source, key)`.
- `fyai_inbox_note_cursor(ctx, source, cursor)` becomes
  `fyai_inbox_note_cursor(ctx, source, key, cursor)`.
- **Reading an old store.** A string value of a source is used as the
  cursor of its subscription when the source has exactly one subscription.
  Otherwise it is dropped. The next publish writes the mapping. The offset
  cursors of `fyai source lines` keep their meaning, so a line source
  resumes across the upgrade.
- The cursor that is stored at publish is the cursor of the newest event
  of that subscription that the published turn holds. If the turn holds no
  event of the subscription, it is the last heartbeat cursor that was seen
  with no event in flight.
- An event without a `cursor` does not move the cursor.

### 9.7 From occurrence to record

`notifications/events/event` maps to the core like this:

| Occurrence | Core |
|---|---|
| `eventId` | `id`, with the same rules (`[A-Za-z0-9-_.:/@+=]`, 128 bytes) |
| `name` | `kind` |
| `data` | `data`, checked against `payloadSchema` |
| `cursor` | `cursor` of the subscription |
| `timestamp` | the record `time`; `stale` and `max_age` count from it, capped at the receive time |
| `_meta["io.github.pantoniou.fyai/decision"]` | `decision` (from `fyai source decide`) |

The id ring, the schema check, the principal, the trust, the route, the
decisions and the bound actions do not change (`fyai_evcore.c:897-1000`).
The credit check (step 6 of the current validation) applies only to a
subscription with credits of the delivery extension (section 9.10). The
`ack`, `reject`, `handled` and `expired` hooks of `struct fyai_evcore_ops`,
`fyai_evcore_tell_handled()` and `fyai_evcore_ack_expired()` stay: the MCP
client implements them with the outcomes of section 9.10, and they do
nothing for a source without the extension. The `publish` hook gains the
subscription key and the cursor: `publish(core, key, cursor)`.

An event that fails validation is counted `rejected` and shown as a
diagnostic, as now. Only a source with the delivery extension is told.

### 9.8 Model frame

Unchanged (`evcore_text`, `fyai_evcore.c:545-595`): the
`<external-data source= kind= id= render=>` frame, the trust note and the
answer line. The kind is the event type name.

### 9.9 Order across event types

The Events extension orders events only within one subscription. In
practice, a source over stdio or a tunnel writes all its notifications into
one pipe, so fyai receives them in the order of the source. Events of
different subscriptions can change order in these cases:

- over HTTP, where each `events/stream` is a POST of its own;
- in `poll` delivery, where each subscription polls on its own timer;
- when one subscription is behind the others: paused by the window, out of
  credits, or opening its stream again;
- at a replay after a restart, where each subscription starts from its own
  cursor.

Two measures, and no hold buffer (a hold would add latency to every event):

1. **One turn, in timestamp order.** When the events of one source are
   delivered together in one model request (`fyai_event_inject()` queue,
   and a delivery to a conversation branch), they are sorted by
   `timestamp`, then by the order of arrival. The sort is stable and only
   within one source. An event without a valid RFC 3339 `timestamp` keeps
   its arrival place, and the events around it are not moved across it.
   Events that went to different turns are not reordered.
2. **A rule for source authors.** Events that depend on each other (a
   message, its edits, its reactions) go in **one** event type with a
   discriminator field, for example `slack.event` with
   `type: message|edit|reaction`, so that they share one subscription and
   its order. `doc/event-sources-sdd.md` ("Event types") and the docstring
   of `python/fyai_source.py` say so. Our own sources follow it.

Implementation: `fyai_evcore_order()` in `src/events/fyai_evcore.c` sorts
the pending deliveries of one core before they are framed. The built-in
sources (`fleet`, `agents`, `monitor`, `subagents`) have one order already
and are not sorted.

### 9.10 The delivery extension (`io.github.pantoniou.fyai/delivery`)

The Events extension gives the source no feedback. This extension gives it
back to sources that ask for it: our own servers, `python/fyai_source.py`,
and any third-party source that wants it. It is optional on both sides. A
standard server never sees it, and fyai works fully without it.

**Negotiation.** fyai puts
`"io.github.pantoniou.fyai/delivery": {}` in
`clientCapabilities.extensions` when the server entry has `events` on and
`events/outcomes` is true (the default). The server declares it in
`server/discover`:

```json
{"capabilities": {"extensions": {
  "io.modelcontextprotocol/events": {"listChanged": true},
  "io.github.pantoniou.fyai/delivery": {"credits": true}}}}
```

- `credits` (bool, default false): the source paces itself with credits.
- The extension is used only together with the Events extension. fyai
  ignores it on a server without events.

**Outcome notification** (client to server):

```json
{"method": "notifications/io.github.pantoniou.fyai/outcome", "params": {
  "eventId": "C0123ABCD/1700000000.000100",
  "name": "message",
  "subscriptionId": 7,
  "outcome": "published",
  "cursor": "1700000000.000100",
  "branch": "conv/slack/C0123ABCD",
  "credits": 1}}
```

| Field | Rule |
|---|---|
| `eventId`, `name` | The event that the outcome is for. |
| `subscriptionId` | The JSON-RPC id of the `events/stream` that carried the event. Absent for `events/poll`. |
| `outcome` | `published`, `answered`, `dropped`, `rejected` or `duplicate`. |
| `cursor` | With `published`: the cursor of the subscription that fyai stored in this publish. |
| `branch` | With `published`: the conversation branch that took the event, when a route gave it one. |
| `reason` | With `dropped`: `route`, `decider` or `expired`. |
| `problems` | With `rejected`: at most 16 strings of at most 512 bytes each, from `fyai_schema_validate()`. |
| `credits` | Only when credits were negotiated: the credits returned, 1 or 0. |

When each outcome is sent:

| Outcome | When | Terminal |
|---|---|---|
| `published` | The turn that holds the event is stored, or the `published` note of a conversation member is stored by the owner (`doc/event-durability-sdd.md` §3.3). Today's ack point. | yes |
| `dropped` | A route drops the event, a decider drops it, or it is older than `max_age` when it would be delivered. | yes |
| `rejected` | The event fails validation (section 9.7). | yes |
| `duplicate` | The id ring finds an id that fyai already has. A source that resends after it lost an outcome is thus released. | yes |
| `answered` | A bound action that names the event, or defaults to it, succeeds. It is sent beside the terminal outcome, before or after it. | no |

- Each event gets exactly one terminal outcome on a connection that
  stays up. Outcomes of one subscription are sent in the order of the
  events.
- Events made with `/event` (manual ids) get no outcome, as today.
- Over stdio and tunnels, the outcome is a notification. Over HTTP, it is
  a POST with the modern headers (`Mcp-Method:
  notifications/io.github.pantoniou.fyai/outcome`), and the server answers
  202. Its params carry no request meta.
- **Outcomes are hints, and the cursor is the authority.** A source with
  the extension keeps an event until its terminal outcome, or until the
  cursor of a new `events/stream` or `events/poll` passes it. An outcome
  that is lost with a broken connection is covered by the cursor of the
  next stream. This brings back the guarantee of `fyai/events`: kept
  until fyai stored it.

**Credits.** With `credits: true` on the server:

- `events/stream` carries
  `_meta["io.github.pantoniou.fyai/credits"]: N`, with
  N = `events/window` − `in_flight` of the subscription.
- The server sends at most N events after `notifications/events/active`.
  It then waits for the `credits` of terminal outcomes; each one returns 1.
- fyai does not cancel and resubscribe for the window (section 9.5), so
  the window causes no replay.
- An event over the credit is delivered, counted, and gives one warning
  per connection ("NAME sends without credit").
- `events/poll` takes no credits; `maxEvents` already bounds it.

Implementation: `mcp_delivery_outcome()` in `lib/libfymcp/fyai_mcp.c`
implements the `ack`, `reject`, `handled` and `expired` hooks of the core,
and `struct mcp_events_sub` gains `unsigned int credits` and
`bool delivery`.

## 10. Claude Code channels adapter

Configuration:

```yaml
mcp:
  servers:
    telegram:
      command: bun
      args: [run, server.ts]
      channel:
        principal: /meta/user_id
        conversation: [/meta/chat_id]
        actions:
          reply: {bind: {chat_id: /meta/chat_id}}
        render: {title: "{meta/user}", text: content}
      trust: {owner: ["12345"]}
```

- `channel: true` (or a mapping) forces `protocol: legacy`. Claude Code
  does the same with `MCP_PROTOCOL_NEGOTIATION=legacy`, because a channel
  cannot run on 2026-07-28.
- If the `initialize` result has `capabilities.experimental["claude/channel"]`,
  the server becomes a source with one synthetic event type, `channel`:

```json
{"name": "channel", "delivery": ["push"],
 "payloadSchema": {"type": "object", "required": ["content"],
   "properties": {"content": {"type": "string"},
                  "meta": {"type": "object",
                           "additionalProperties": {"type": "string"}}}}}
```

- `notifications/claude/channel {content, meta}` becomes an event of
  kind `channel`:
  - `data` is `{content, meta}`.
  - Keys of `meta` that do not match `^[A-Za-z0-9_]+$` are dropped, as
    Claude Code drops them.
  - `content` over 64 KiB is cut at a UTF-8 boundary, with a warning.
  - The id is `ch-<start time of the connection>-<sequence>`.
  - There is no cursor.
- A channel cannot send again, so its events are committed to the inbox
  on accept, as a built-in source's are (`durable: true` by default).
- The `channel` mapping keys are the kind extras of section 9.2. The
  principal, the trust and the route work as for any source. With no
  `principal`, the trust is `unlisted`, and the trust note tells the model
  that the text is data. An ungated channel is a prompt-injection path,
  so the user guide says so.
- The server's `instructions` (section 4.5) tell the model how to reply.
  The `reply` tool is a normal MCP tool, or a bound action when `actions`
  is set.
- `experimental["claude/channel/permission"]` is ignored. fyai sends no
  `notifications/claude/channel/permission_request`. See section 16,
  question 4.
- A channel server without `channel` in the configuration is a tool
  server. Its channel notifications are dropped and counted, and
  `/mcp status` says "channel (not enabled)".

## 11. Authorization (2026-07-28)

`lib/libfymcp/fyai_mcp.c` (`mcp_oauth_*`) and `src/auth/fyai_mcp_oauth.c`.

### 11.1 Discovery order

1. **Protected resource metadata (RFC 9728).** Use `resource_metadata`
   of the `WWW-Authenticate` challenge when it is there. Otherwise try, in
   order:
   - `https://HOST/.well-known/oauth-protected-resource/PATH`
   - `https://HOST/.well-known/oauth-protected-resource`

   This applies at startup too. It replaces the hard failure on a 401
   without `resource_metadata` (`:3071-3077`).
2. The `resource` of the metadata must equal the canonical endpoint
   (scheme and host in lower case, no fragment). If it does not, discovery
   fails. It no longer falls back to the endpoint in silence
   (`:2738-2766`).
3. **Authorization server metadata.** For an issuer with a path, try in
   order:
   - `/.well-known/oauth-authorization-server/PATH`
   - `/.well-known/openid-configuration/PATH`
   - `PATH/.well-known/openid-configuration`

   For an issuer without a path:
   - `/.well-known/oauth-authorization-server`
   - `/.well-known/openid-configuration`

   `mcp_oauth_metadata_url` (`:1941`) becomes a list of candidates.
4. `code_challenge_methods_supported` must contain `S256`. If it is absent
   or lacks `S256`, discovery fails with "authorization server does not
   support PKCE S256".
5. The `issuer` of the metadata must equal the issuer URL it was fetched
   for, byte for byte.

### 11.2 Client registration, in order

1. A configured client (`auth.client`), as now.
2. **CIMD.** If the metadata has
   `client_id_metadata_document_supported: true`, the `client_id` is
   `mcp/oauth/client_metadata_url`. The default is the fyai client
   document; see section 16, question 2. The document is static:

   ```json
   {"client_id": "https://<host>/fyai/oauth-client.json",
    "client_name": "fyai",
    "client_uri": "https://github.com/pantoniou/fyai",
    "redirect_uris": ["http://127.0.0.1/callback"],
    "grant_types": ["authorization_code", "refresh_token"],
    "response_types": ["code"],
    "token_endpoint_auth_method": "none",
    "application_type": "native"}
   ```

   The loopback receiver uses `http://127.0.0.1:PORT/callback`. RFC 8252
   §7.3 lets the port vary.
3. **DCR**, if there is a `registration_endpoint`. The request adds
   `"application_type": "native"` (SEP-837) to the current body
   (`:2881-2887`). DCR is deprecated, so a successful DCR logs an info line.
4. Otherwise, fail with "configure auth.client for NAME (no CIMD, no
   registration endpoint)".

### 11.3 Scopes and step-up

- **Scopes of the authorization request.** The configured `auth.scopes`
  when set, else the `scope` of the challenge, else `scopes_supported` of
  the protected resource metadata, else no `scope` parameter.
  `mcp_oauth_scope_param` (`:2295`) gets the challenge.
- **Step-up.** HTTP 403 with
  `WWW-Authenticate: Bearer error="insufficient_scope", scope="..."` in
  a call or at startup:
  - Authorize again with the union of the scopes that were granted and the
    scopes of the challenge, then repeat the request.
  - At most 2 step-ups per call.
  - It needs `allow_browser`. Without it, the call fails with "NAME needs
    scope S: run /mcp login NAME".
  - Any other 403 stays terminal.

### 11.4 Issuer checks (RFC 9207, SEP-2468, SEP-2352)

- If the authorization response has `iss`, it must equal the stored
  issuer, byte for byte. If the metadata has
  `authorization_response_iss_parameter_supported: true`, `iss` is
  required.
- The OAuth record is keyed by server **and issuer**:
  the record `mcp-auth-NAME.json` gains `issuer`. If discovery finds
  another issuer, the dynamic registration and the tokens are not used:
  - DCR clients are registered again;
  - CIMD needs nothing;
  - a configured client fails with "issuer changed from A to B".
- A record without `issuer` (old) is used once, then the issuer is
  written.

### 11.5 Unchanged

PKCE S256, `resource` on authorize, exchange and refresh, the loopback
receiver, the refresh timer, the store lock, `fyai mcp oauth import-client`.

## 12. Tool results and tool definitions

### 12.1 `tools/list`

- Keep `title`, `annotations` (`readOnlyHint`, `destructiveHint`,
  `idempotentHint`, `openWorldHint`), `outputSchema` and `icons` with each
  tool in the catalogue.
- The model-facing schema (`:3030-3054`) is unchanged.
- `inputSchema` may use any JSON Schema 2020-12 keyword. A `$ref` to an
  external URL is not resolved; the tool is offered and the arguments are
  not checked locally.
- The tool list shows `title` and the hints. A tool with
  `destructiveHint: true` and not `readOnlyHint` is marked `!`. The hints
  do not change permissions.
- The `tools/list` order of the server is kept.

### 12.2 `tools/call` result (`mcp_tool_output`, `:4456`)

| Item | Output to the model |
|---|---|
| `text` | the text, as now |
| `image` | stored as an attachment (`doc/media.md`) and given to the model as an image when the provider takes images, else `[image MIME, N bytes, stored as ID]` |
| `audio` | stored as an attachment; text `[audio MIME, N bytes, stored as ID]` |
| `resource` with `text` | `<resource uri="...">text</resource>` |
| `resource` with `blob` | stored as an attachment; text `[resource URI, MIME, N bytes]` |
| `resource_link` | `[resource link: URI name="..." mime="..."]`; it can be read with `mcp_resource` |
| `structuredContent` | if the tool has `outputSchema`, checked with `fyai_schema_validate()`; a mismatch fails the call with the problems. If `content` has no item, the JSON of `structuredContent` is the output. Otherwise the content is the output, and `structuredContent` is stored with the tool result for the display. |
| `isError: true` | the call fails, as now; the output is the content |

`annotations` on content items (`audience`, `priority`): an item with
`audience: ["user"]` only is shown to the user and not given to the
model.

## 13. Our own servers

### 13.1 `lib/libfymcp/fyai_mcp_server.c` (new)

There is one server-side implementation for every MCP server in fyai:

```c
struct fyai_mcp_server_ops {
	fy_generic (*tools_list)(void *data, struct fy_generic_builder *gb);
	int (*tools_call)(void *data, fy_generic id, fy_generic params,
			  struct fyai_mcp_server_reply *reply);
	fy_generic (*events_list)(void *data, struct fy_generic_builder *gb);
	int (*events_stream)(void *data, struct fyai_mcp_server_stream *st,
			     fy_generic params);
	int (*events_poll)(void *data, fy_generic params,
			   struct fyai_mcp_server_reply *reply);
	void (*stream_cancel)(void *data, struct fyai_mcp_server_stream *st);
};

struct fyai_mcp_server *
fyai_mcp_server_create(const char *name, const char *version,
		       const char *instructions,
		       const struct fyai_mcp_server_ops *ops, void *data);
fy_generic fyai_mcp_server_handle(struct fyai_mcp_server *srv,
				  struct fy_generic_builder *gb,
				  fy_generic message);
int fyai_mcp_server_stream_send(struct fyai_mcp_server_stream *st,
				const char *method, fy_generic params);
```

It handles:

- `server/discover`, the request meta, `-32022` with `data.supported`,
  `-32602` for missing meta, and `resultType: "complete"` on every result.
- `initialize` and `notifications/initialized` for legacy clients. A legacy
  client gets tools only; event methods need the modern era.
- `ping` for legacy clients.
- `notifications/cancelled` for stream requests.
- The heartbeat timer of each stream.
- `subscriptions/listen` with an acknowledgement and no notifications
  (our servers do not change their lists).

It is transport-free: the callers frame messages on stdio, on a tunnel or
on `control_request`.

### 13.2 Users of the module

| Server | File | Change |
|---|---|---|
| `fyai source lines` | `src/cmd/fyai_cmd_source.c` | Event type `--kind` (default `line`), `delivery: ["push", "poll"]`, `payloadSchema` from `--schema`/`--schema-json` (or `{type: string}`), `inputSchema` `{type: object, properties: {}}`. `events/stream` with cursor C skips C bytes of output, as `--cursor-file` did. `events/poll` serves up to `maxEvents` lines. It declares the delivery extension with `credits: true` and stops reading the command pipe at zero credits, as today. With a client that has no delivery extension, it stops reading while the output buffer to the client holds more than 64 KiB. The end of the command is `notifications/events/terminated {reason}` on each stream. `--cursor-file` is removed. |
| `fyai source decide` | `src/cmd/fyai_cmd_source_decide.c` | Proxies a modern source. It passes every message but `notifications/events/event`. A `drop` decision swallows the event and, when the upstream source declared the delivery extension, sends it `dropped` with `reason: "decider"` and its credit. Any other decision adds `_meta["io.github.pantoniou.fyai/decision"]`. It declares the delivery extension to the client when the upstream source does, and passes outcomes upstream as they are. |
| Claude Code CLI provider | `src/provider/fyai_claude_cli.c:325-382` | Use the module. It answers both eras, so Claude Code works with either negotiation. |
| Claude-SDK relay, conversation members | `src/remote/fyai_claude_sdk.c:3446-3540` | Use the module. |
| Attached sources (Python) | `python/fyai_source.py` | Speak modern MCP over the attach tunnel (13.3). |

### 13.3 Attached sources (`doc/event-attach-sdd.md`)

- The frames `fyai_source_attach`, `fyai_source_mcp`, `fyai_source_detach`
  and `fyai_source_close` do not change.
- The MCP messages inside `fyai_source_mcp` are modern: `server/discover`,
  `events/list`, `events/stream`, and `tools/call` for bound actions.
- The attach answer `{name, branch, cursor?}` changes its `cursor` to the
  mapping of section 9.6.
- `sources.NAME.ping` is replaced by `sources.NAME.heartbeat` (seconds,
  default 30), which fyai sends as `heartbeatMs`. Owner-side `ping`
  (`mcp_attach_ping_*`, `fyai_mcp.c:5375-5440`) is removed; the silence
  rule of section 9.4 takes its place.
- `python/fyai_source.py`:
  - `Source.send(kind, id, data, cursor=None)` keeps its signature.
  - It keeps a replay ring of the last `history` events (default 1024).
  - `events/stream` with a cursor replays the events after it. A cursor
    older than the ring gives `truncated: true`.
  - It declares the delivery extension with `credits: true`. An event
    leaves the ring at its terminal outcome, or when a stream cursor
    passes it. It is sent only while the subscription has credit, as
    today.
  - `QueueFull` is raised when the ring is full of events that have no
    terminal outcome.
  - The `Ack` class becomes `Outcome` (the params of the notification),
    and `on_ack` becomes `on_outcome`.

## 14. Configuration changes (`data/config.schema.yaml`)

| Key | Change |
|---|---|
| `mcp/protocol` | New: `auto` \| `modern` \| `legacy`, default `auto`. |
| `mcp/protocol_version` | Removed from the schema. A value still in a configuration gives a warning "replaced by mcp/protocol", and it is ignored. |
| `mcp/probe_timeout` | New: seconds, default 5. |
| `mcp/mrtr_rounds` | New: integer, default 8. |
| `mcp/oauth/client_metadata_url` | New: https URL, default the fyai client document. |
| `mcp/servers/NAME/protocol` | New, as `mcp/protocol`. |
| `mcp/servers/NAME/protocol_version` | Accepted for one release: it implies `protocol: legacy` and the version that is requested. Warning "deprecated: use protocol". |
| `mcp/servers/NAME/command`, `args`, `env`, `cwd`, `transport`, `timeout`, `enabled`, `auth_token` | Added to the schema. They are read today and not documented. |
| `mcp/servers/NAME/events` | `bool` or `{delivery: auto\|push\|poll, window: int (16), heartbeat: seconds (30), max_age: seconds, outcomes: bool (true), subscribe: [{name, arguments}], kinds: {TYPE: {principal, conversation, actions, render, durable, stale, max_age}}}`. |
| `mcp/servers/NAME/channel` | New: `bool` or `{principal, conversation, actions, render, durable}`. |
| `mcp/servers/NAME/roots` | New: `project` (default) \| `none` \| list of paths in the project. |
| `mcp/servers/NAME/elicitation` | New: `ask` (default) \| `decline`. |
| `mcp/servers/NAME/tasks` | New: bool, default true. |
| `mcp/servers/NAME/cursor_file` | Removed (line sources). |
| `sources/NAME/ping` | Replaced by `sources/NAME/heartbeat`. `ping` gives an error that names the new key. |

The `fyai/events` key `credits` was never configurable.
`FYAI_EVCORE_CREDITS` stays as the default of `events/window`.

## 15. Out of scope

- `webhook` delivery of events. It needs a public https endpoint, which
  `fyai serve` could give later.
- Sampling.
- Prompts (`prompts/list`, `prompts/get`) and completion
  (`completion/complete`).
- Caching of list results by `ttlMs` and `cacheScope` across invocations.
- Server cards (`/server-card`, `/.well-known/ai-catalog.json`).
- The Claude channel permission relay.
- The legacy HTTP+SSE transport, and WebSocket.
- The draft revision (2027-03-30). One item there, optional `_meta` on
  `ElicitResult` and `ListRootsResult`, already parses because fyai
  ignores unknown members.

## 16. Open questions

1. **Vendor prefix.** `io.github.pantoniou.fyai` follows the
   reverse-domain rule without a domain of our own. Change it before
   step 9 if fyai gets a domain, because sources will hard-code it.
2. **CIMD document host.** CIMD needs an https URL with a path that fyai
   controls, for example a GitHub Pages file of `pantoniou/fyai`. Until
   it exists, the default of `mcp/oauth/client_metadata_url` is empty,
   and CIMD is skipped.
3. **Elicitation in sub-agents.** Decline (the plan), or relay the
   question to the parent as `ask_parent` does?
4. **Channel permission relay.** Map
   `notifications/claude/channel/permission_request` to fyai's own
   confirmation of a tool call? fyai has no per-call approval dialog of
   that shape today.
5. **Window and push without credits.** For a source without the
   delivery extension, cancel and resubscribe (the plan) costs a replay
   of up to one window of events. A server that offers `poll` could be
   moved to poll while the window is full instead. Measure with a
   third-party source first. Sources with credits do not have this cost.
6. **Registration of the delivery extension.** Publish its definition
   (this section 9.10) as a document of its own in the repository, so that
   other harnesses and source authors can implement it.

## 17. Work, in order

Each step is one or more commits that build and pass the full suite. A
step lists its commits as `subsystem: subject`, the files, and its tests.
Docs that describe behaviour (`doc/user-guide.md`, `doc/commands.md`,
`doc/mock-provider.md`, `doc/source-layout.md`) change in the commit that
changes the behaviour.

### Step 1. Transport groundwork

- `net: dispatch the messages of an SSE answer as they arrive` (7.1).
  Files: `src/net/fyai_jsonrpc.c`.
- `net: add stream requests` (7.2). Files: `src/net/fyai_jsonrpc.[ch]`.
- `net: pass the method and params to the HTTP header hook` (7.3).
- `net: send notifications/cancelled on cancel over stdio and tunnels`.
- Tests:
  - `tests/fyai_jsonrpc_test.c`: an SSE answer with a request before the
    result is served before completion; stream notifications are routed by
    subscription id and by progress token; cancel sends the notification.
  - Full ASAN suite.

### Step 2. Legacy era made correct

- `mcp: negotiate the protocol version of initialize` (4.1, legacy part).
  It requests `2025-11-25`, refuses versions outside the list, sends
  `MCP-Protocol-Version` only after negotiation, and removes the default
  `2024-11-05` from `fyai_config.c:722`, `:3506` and the schema.
- `config: document the MCP server keys that are read` (section 14, the
  undocumented keys).
- Tests: `mcp_version_negotiate` (the mock returns 2024-11-05, then
  2099-01-01); `mcp_lifecycle` is updated.

### Step 3. Modern era

- `mcp: add the era probe and server/discover` (4.1). New
  `lib/libfymcp/fyai_mcp_proto.h` holds the version lists, the reserved
  `_meta` key names, and the error codes `-32020`, `-32021`, `-32022`.
- `mcp: build request meta and read resultType` (4.2).
- `mcp: send the modern HTTP headers and drop sessions in the modern era`
  (4.3, including `x-mcp-header`).
- `mcp: add protocol and probe_timeout configuration`.
- Mock work:
  - `tests/mock/mock_mcp_stdio.py --era modern|legacy|2024`.
  - The HTTP mock server (`fyai __mock-server`) gains scenario `era`, and
    `match` on `mcp_method`, `mcp_name`, `mcp_param`. It answers GET and
    DELETE with 405 in the modern era.
- Tests:
  - `mcp_era_stdio_modern`, `mcp_era_stdio_legacy`, `mcp_era_stdio_exit`
    (a legacy server that exits on an unknown method);
  - `mcp_era_http_modern`, `mcp_era_http_legacy`, `mcp_era_unsupported`
    (`-32022` and retry);
  - `mcp_modern_headers`, `mcp_x_mcp_header`
    (base64 encoding, an invalid tool dropped).

### Step 4. Shared server module

- `mcp: add the server-side module` (13.1). New
  `lib/libfymcp/fyai_mcp_server.[ch]` and a unit test
  `tests/fyai_mcp_server_test.c`.
- `provider: serve the claude cli tools with the MCP server module`.
- `remote: serve the claude sdk members with the MCP server module`.
- Tests: `claude_code_mcp`, `claude_sdk*` pass in both eras (the mock
  Claude sends `initialize` or `server/discover`).

### Step 5. Elicitation, roots, instructions

- `mcp: answer roots/list and elicitation/create` (5.1).
- `mcp: open the GET stream of every legacy HTTP server` (5.1).
- `mcp: retry input_required results` (5.2).
- `mcp: ask the user for form and URL elicitations` (5.3, 5.4).
- `mcp: give the instructions of a server to the model` (4.5).
- Tests: `mcp_legacy_roots`, `mcp_legacy_elicit_form`,
  `mcp_legacy_elicit_url`, `mcp_mrtr_elicit`, `mcp_mrtr_roots`,
  `mcp_mrtr_rounds`, `mcp_elicit_decline_subagent`, `mcp_instructions`.
  The PTY tests answer the form with the steps of the PTY driver
  (`doc/pty-driver.md`).

### Step 6. List changes, progress, cancellation

- `mcp: listen for list changes` (6.1, modern and legacy).
- `mcp: show progress of a tool call` (6.3).
- `mcp: cancel a call on the server` (6.4).
- Tests: `mcp_tools_list_changed_modern`, `mcp_tools_list_changed_legacy`,
  `mcp_progress_http`, `mcp_progress_stdio`, `mcp_cancel_stdio`,
  `mcp_cancel_http`.

### Step 7. Tool results

- `mcp: keep the annotations, title and output schema of a tool` (12.1).
- `mcp: give images, audio and resources of a tool result` (12.2).
- `mcp: validate structured content` (12.2).
- Tests: `mcp_result_image`, `mcp_result_resource_link`,
  `mcp_result_structured`, `mcp_result_structured_invalid`,
  `mcp_result_audience`.

### Step 8. Tasks

- `mcp: run tool calls as tasks` (section 8).
- Tests: `mcp_task_poll`, `mcp_task_notify`, `mcp_task_input`,
  `mcp_task_cancel`, `mcp_task_expired`.

### Step 9. Events

- `events: key source cursors by subscription` (9.6). Files:
  `src/events/fyai_inbox.[ch]`. Unit test: an old string cursor is read
  as the cursor of a single subscription.
- `events: make credits optional in the event core` (9.7). Files:
  `src/events/fyai_evcore.[ch]`. The `fyai/events` client keeps its
  credits, so the tree builds and its tests pass.
- `mcp: subscribe to the events of a server` (9.1-9.5). It adds
  `io.modelcontextprotocol/events` beside `fyai/events`.
- `events: order the events of a source in one turn by timestamp` (9.9).
- `mcp: send delivery outcomes and credits` (9.10).
- `source: serve lines as Events extension streams` (13.2).
- `source: proxy Events extension sources in source decide` (13.2).
- `python: speak the Events extension in fyai_source` (13.3).
- `mcp: use heartbeats for attached sources` (13.3).
- `tests: move the event sources to the Events extension`. It rewrites
  `tests/mock/mock_mcp_events.py`, `mock_mcp_events_http.py` and
  `mock_attach_*.py`, and updates every case of the "Events", "Sources"
  and "Attach" rows of the test table.
- `mcp: remove the fyai/events extension`. It deletes
  `MCP_EVENTS_CAP`, `mcp_events_negotiated`, `mcp_events_relist*`,
  the `fyai/events` paths of `mcp_ev_ack`, `mcp_ev_reject` and
  `mcp_ev_handled` (the delivery extension keeps the hooks), the
  `fyai/events` branches of `mcp_serve`, `cursor_file`, and the `ping` of
  attached sources. Afterwards, `git grep -n 'fyai/events\|notifications/fyai'`
  gives nothing in `src/`, `python/`, `tests/` and `data/`.
- New tests: `mcp_events_push`, `mcp_events_poll`, `mcp_events_window`,
  `mcp_events_heartbeat`, `mcp_events_truncated`, `mcp_events_arguments`,
  `mcp_events_kinds_config`, `mcp_events_list_changed`,
  `mcp_events_cursor_upgrade`, and for the delivery extension
  `mcp_events_order_turn` (two types over HTTP, delivered in one turn in
  timestamp order), `mcp_events_order_no_timestamp`, and
  `mcp_delivery_published` (cursor and branch), `mcp_delivery_dropped`
  (route, decider, expired), `mcp_delivery_rejected`,
  `mcp_delivery_duplicate`, `mcp_delivery_answered`,
  `mcp_delivery_credits` (no replay when the window is full),
  `mcp_delivery_absent` (a standard server gets no outcome), and
  `mcp_delivery_http` (outcomes as POSTs).
- Run `ctest --test-dir build -j96 --repeat until-fail:5` and the full ASAN
  suite.

### Step 10. Channels

- `mcp: accept Claude Code channel servers as sources` (section 10).
- Mock: `tests/mock/mock_mcp_channel.py`.
- Test: `mcp_channel`.

As built:

- A message that finds the window full waits in memory (at most 256), and is
  taken when the window has room. It is durable only from then on.
- A sub-agent does not start a server that has `channel`, so it cannot take
  the messages of the session.
- The instructions of the server go with its first tool, after a line that
  says which events are its `<channel>` messages.
- `/mcp status` has a `channel` column. The count of lost messages is in the
  rows of `list` (kind `sources`), so a server that is not enabled does not
  show one.
- There is one case, `mcp_channel`. No case stops fyai to test the replay of
  a durable message; the inbox cases of the event core cover that path. No
  published channel server was run.

### Step 11. Authorization

- `mcp: probe the well-known protected resource metadata` (11.1, items
  1-2).
- `mcp: discover OpenID Connect authorization servers` (11.1, items 3-5).
- `mcp: register with a client ID metadata document` (11.2).
- `mcp: choose scopes from the challenge and step up on insufficient_scope`
  (11.3).
- `mcp: bind OAuth clients and tokens to the issuer` (11.4).
- Tests: `mcp_oauth_wellknown`, `mcp_oauth_oidc`, `mcp_oauth_no_s256`,
  `mcp_oauth_cimd`, `mcp_oauth_scope_challenge`, `mcp_oauth_stepup`,
  `mcp_oauth_iss`, `mcp_oauth_issuer_change`; unit tests in
  `tests/fyai_mcp_oauth_test.c` for the candidate URL lists.

### Step 12. Close

- `doc: describe MCP 2026-07-28 in the user guide`. It covers user guide
  §10 (`protocol`, `events`, `channel`, `roots`, `elicitation`, `tasks`),
  `ninja docs-commands`, and the move of the as-built parts of
  `doc/event-sources-sdd.md` and `doc/event-attach-sdd.md` from "Design"
  to "As built".
- `doc/mcp-modern-plan.md` gets status "Built" and a list of what
  differed from the plan.

## Deviations of Step 9c (as built)

- The outcome carries `eventId`, `outcome`, and `cursor`, `branch`, `reason`
  or `problems` where they apply. `name` and `subscriptionId` are not sent
  yet.
- Credits (`_meta` credits on `events/stream`) are not built. The window of
  16 pauses the streams instead: an event that arrives with no place is
  ignored (not rejected), the streams are cancelled, and they start again
  from the stored cursor when 8 places are free (`mcp_ev_window_*`).
- The switch is the server key `event_outcomes` (default true), not
  `events/outcomes`: `events` is still a boolean.
- `duplicate` comes from the new optional hook `duplicate` of
  `struct fyai_evcore_ops`.
- Ordering (9.9) is done when the event is queued (`waitq_order_slot()`),
  not at framing: an event goes before later events of its source that no
  turn or waiter has taken. It needs the `timestamp` and a resending source.

## Deviations of Step 9d (as built)

- `fyai/events` is gone from the client, `fyai source lines`/`decide`,
  `python/fyai_source.py` and the attach path. An attached source is a
  modern server (`proto_mode` modern); `ping` is replaced by the heartbeat of
  `events/stream` (`sources.NAME.heartbeat`; `ping` is refused with a message).
- `mcp/protocol` now defaults to `auto`. A server configured for events that
  speaks only the legacy protocol gets a warning and no events.
- Without credits, a source paces itself: `fyai source lines` and the Python
  library keep at most 16 events in flight, and count the terminal outcomes
  of the delivery extension. A client without the extension gets no pacing.
- `cursor_file` is removed (an error names the reason); a stream starts at the
  cursor that fyai gives in `events/stream`. Resuming needs a stored branch.
- A stream that ends with an error is shown once as a warning
  ("refused the stream of its events").

## Deviations of Step 11 (as built)

- Built: well-known probing, OIDC fallback, resource/issuer/S256 checks,
  scope fallback (challenge `scope`, then `scopes_supported`), `iss` check of
  the authorization response (required when the metadata says so), and
  `application_type: native` in DCR. The record already carried the issuer.
- Step-up: a 403 `insufficient_scope` on a tool call (with `allow_browser`)
  authorizes again with the union of the scopes and the ones the challenge
  names, at most twice per call; without `allow_browser` the call fails with
  "run /mcp login NAME". Startup 403s are not stepped up.
- Tests: `mcp_oauth_oidc`, `mcp_oauth_no_s256`, `mcp_oauth_iss`,
  `mcp_oauth_stepup`.
- CIMD is built as `mcp/servers/NAME/auth/client_metadata_url`, with no
  default: fyai has no hosted document.

## Status

Built, except as listed in the deviation sections (real credits on
`events/stream`, the `events` mapping with the `kinds` merge, a default
client ID metadata document). MCP skills are not part of this plan: see
`doc/mcp-skills-plan.md`.

Verified at the end of the batch: the full suite passes in the normal build
(1595 cases, 3 skipped for missing tools) and in the ASAN build; a PTY case
of the completion popup flaked once under load and passed on three reruns.

### Conformance

The official suite runs against fyai as the client when the build has
`-DFYAI_MCP_CONFORMANCE=ON` (`doc/rules/testing.md`). With version 0.2.0,
every client scenario passes: the whole suite at 2025-03-26, 2025-06-18,
2025-11-25 and 2026-07-28, and each extension scenario (skills, client
credentials, workload identity, enterprise-managed authorization, DPoP). The
server scenarios do not run: fyai serves no HTTP MCP server.

### Deviations of the events settings

`events` stays a boolean. The window and the heartbeat are the flat keys
`event_window` (default 16, at least 2) and `heartbeat` (seconds), next to
`event_outcomes`, instead of a mapping under `events`: a mapping would have
needed a boolean-or-mapping schema for no gain. The `kinds` merge is not
built.

### Latest-only event kinds

A kind with `overflow: latest` (hint in the kind `_meta`, or `event_policy`
of the server entry, which wins) keeps at most `depth` events waiting for a
turn. The new event takes the place of the oldest waiting one
(`fyai_waitq_supersede`): its credit returns, the source hears `dropped`
with reason `superseded`, and no cursor is sent, so it cannot pass events in
flight. Events that a turn has taken are never cancelled. Such a kind never
fills the window, so it cannot pause the streams of the other kinds.

### Deviations of the cursor key

A server of the Events extension has one cursor for each of its event types,
whatever their number. The store keeps the cursor of a type under the key
`SOURCE\x1fTYPE`. A branch with the key `SOURCE` alone, from an older fyai, is
read when the server lists one type. An attached source has one cursor, under
`SOURCE`. The mapping of section 9.6 (`source -> {key -> string}`) is not
built: the key carries the subscription.

### Deviations of the last batch

- **Progress token.** A call carries `_meta.progressToken` set to its
  JSON-RPC id (a number), not `"fyai-" + id`.
- **Legacy HTTP cancel.** `jsonrpc_conn_cancel_post()` makes the abort of a
  transfer follow with a POST of `notifications/cancelled`, after the abort,
  not before. The modern era only closes the connection.
- **`elicitation/complete`.** After `accept` the legacy call has nothing to
  wait for: the server holds the answer of the call itself, and the
  notification is ignored.
- **`-32042`.** The pages are asked in one round with the machinery of MRTR
  (`url_retry`); the call goes again once, with the same arguments and no
  `inputResponses`. One page that is declined fails the call.
- **Images.** An image of a tool result is an image part (with a text part
  for its words) when the model reads images and the bytes are a supported
  type under `media/max_bytes`; otherwise, and for audio, a note. Audio is
  not stored: `enum fyai_media_type` is closed.
- **Tool titles and hints.** Shown by the new `/mcp tools [NAME]`.
- **Tasks.** A call that waits on a task puts its id in the `taskIds` of the
  listen stream, which is sent again each time that the set changes; any
  `notifications/tasks...` with that `taskId` polls at once.
- **Modern Claude.** `fake_claude.py` has `"era": "modern"`; the case
  `claude_code_mcp_modern` runs the CLI provider with `server/discover`.
  The Claude SDK relay has no modern-era case.
