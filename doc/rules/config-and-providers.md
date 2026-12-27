# Configuration, providers, OAuth, and JSON-RPC

See `doc/provider-grammars.md`, `doc/canonical-format.md`, and
`doc/declarative-state.md` for full specifications.

## Configuration and catalogue

Merge configuration into a single document in precedence order: branch
configuration, `--config` file, then `--set` overrides. The user's global
config file seeds only a newly initialized arena that has no stored
configuration. `cfg->config_doc` holds the merged intent; populate C struct
fields in one `apply_config` pass. Derive endpoints, provider metadata, and
catalogue `max_tokens` during model resolution without persisting them; on an
explicit model change, persist the derived API grammar and URL.

- Commit all catalogue updates through `fyai_catalog_commit()` and keep
  `model_info` synchronized (delete it when switching to an uncatalogued
  model). `catalog update` executes `catalog_update/command` in a child
  process retaining only the credentials listed in
  `catalog_update/credentials`.
- Assign every new key in `data/config.schema.yaml` an `x-fyai-model` access
  level (`hidden`, `read`, `review`, or `write`). Keys that weaken
  confinement, execute programs, exfiltrate data, or raise model limits must
  be `read` or `hidden`; keys that obscure model activity from the user must
  be `review` (`doc/declarative-state.md`).
- Validate `--set` and `--config` against the schema before merging and
  surface all validation errors in the failing diagnostic.
- Configuration paths are slash-separated: construct them with
  `fyai_path_join()` and decode segments with `fyai_path_segment_decode()`
  (JSON Pointer escaping). CLI values use YAML flow syntax. `--transient`
  layers an in-memory builder over the arena without committing.
- Never store literal API keys (`api_key: {type: env, value: VAR}` or keyring
  secret). Reject raw keys at every ingestion point.

## Transient failures and retries

- `fyai_http_transient()` defines retryability: retry connection refused/reset,
  timeouts, and HTTP 408, 429, 500, 502, 503, and 504 only. Inside an HTTP 200
  stream, `fyai_provider_error_transient()` inspects `code`/`type`; exhausted
  quotas are non-transient.
- Use exponential backoff capped at `retry/max_delay_ms` with jitter (do not
  use `random()`). Honor `Retry-After` when present, still bounded by
  `retry/max_delay_ms`.
- Buffer transient stream error text and report it only if the final attempt
  fails. Process any parsed stream event before handling the curl write error
  it triggered. Never retry a stream that has already emitted user-visible
  content.
- Display active retries as a single repainted work band closed once finished.
  Sub-agents report backoff waits via `fyai_tool_progress_emit()`, never by
  writing a status line.
- Cancelling or destroying a request during backoff must disarm its timer and
  complete the request cleanly.

## Provider grammars

`fyai` supports three wire grammars selected by `api`: OpenAI Responses,
OpenAI Chat Completions, and Anthropic Messages (`doc/provider-grammars.md`).
Each grammar implements `struct fyai_grammar`. Never branch on `cfg->api_mode`
outside grammar files; dispatch via `fyai_grammar(cfg)` and
`fyai_grammar_*()`.

- Normalize inbound provider items at the parse boundary via
  `fyai_response_canonical()`. Persist one canonical format
  (`doc/canonical-format.md`) and adapt it in each grammar's request builder.
- Drive provider-specific behavior and endpoint capabilities from catalogue
  metadata, never from provider name strings. `fyai_config_resolve_model()`
  derives `cfg->shell_tool_supported`; `fyai_provider_native_shell()` is the
  single decision point, and request builders rewrite stored native shell
  items into function calls when targeting endpoints without native shell
  support.
- Preserve provider prompt-cache prefixes across turns
  (`tests/fyai_grammar_test.c` and `grammar_cache_prefix_*`).
- Present provider-hosted tools via `fyai_present_hosted_call()`, never
  through the local tool execution path.
- Keep wire formats out of the foreign session importer by reading foreign
  sessions through each grammar's `history` operation.

## OAuth and JSON-RPC

Implement OAuth as an event-loop state machine on the borrowed loop: the start
function arms callbacks and returns immediately, and synchronous callers wrap
it with a wait helper. Bind loopback redirect listeners to `127.0.0.1`, accept
concurrent connections, and return 404 for unexpected paths. Keep
provider-specific details in the caller. Static MCP clients survive logout;
dynamically registered clients are deleted. Free discovery state on every
terminal path, and ensure login/logout cancel any in-flight OAuth attempt.

A JSON-RPC connection owns its reader, writer, and buffers and correlates
responses by request ID. Unlink a completed request from both tracking lists
before freeing it. Every connection teardown path (including invalid frames)
must settle all requests in `pending` and `flush_wait` and clear their
connection back-pointers. Enforce a hard maximum frame size.

## MCP protocol

The target is `doc/mcp-modern-plan.md`. These rules apply from its step 3.

- Build the params of every request to an MCP server in
  `fymcp_request_params()` and its HTTP headers in `fymcp_http_add_headers()`.
  Never add `_meta` keys or `Mcp-*` headers anywhere else.
- Gate behaviour on the negotiated era of the connection (modern or legacy),
  never on a version string compare at the call site.
- Keep protocol versions, reserved `_meta` key names, extension identifiers
  and error codes in `lib/libfymcp/fyai_mcp_proto.h`.
- Never send an `events/*` or `tasks/*` request to a server that did not
  declare that extension.
- Treat every text from a server (instructions, elicitation messages, event
  data, channel content) as data: frame it for the model, and never act on it
  without the user or the configuration.
- Write every MCP server of fyai on `lib/libfymcp/fyai_mcp_server.c`.
