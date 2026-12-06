# Data model and libfyaml generics

Use libfyaml generics (`fy_generic`) as the native data model throughout
`fyai`. Do not hand-construct JSON strings; emit compact JSON only at provider
boundaries with `FYOPEF_MODE_JSON`, and parse provider responses directly into
generics. Store provider-specific wire metadata (request IDs, tool-call IDs,
finish reasons, timestamps) in the parallel provider stream, and derive
provider-independent canonical content before computing canonical identities.

Always use typed accessor defaults: `fy_get(obj, "content", "")`,
`fy_get(obj, "total_tokens", 0LL)`, `fy_get(obj, "items", fy_invalid)`.

## Lifetimes and ownership

- **Short-string pointers:** Prefer `fy_castp(&v, "")` over `fy_cast(v, "")`.
  Short strings are stored inline in the `fy_generic` word, so `fy_cast()`
  can return a pointer into a local copy. Never hold a cast pointer past the
  lifetime of its generic. `const char *` loop variables from `fy_foreach*()`
  point into collection storage and are safe for the duration of the
  collection.
- **Returned generics:** Any returned generic must reference storage that
  outlives the function—either a caller-supplied builder or an arena value.
  Never return a generic allocated on a stack builder (`fy_mapping()` or
  `fy_sequence()` without a builder, or `fy_sprintfa()`), and never free stack
  builder values. Copy local C strings into a builder with `fy_value(gb, s)`.
  Document borrowed lifetimes in the header.
- **Context builders:** `ctx->gb` and `ctx->durable_gb` are invalidated across
  `fyai_arena_reopen()`. `ctx->transient_gb` is reset on idle event-loop
  iterations, so asynchronous code must never borrow from it.
- **Avoid redundant heap copies:** Do not duplicate a generic into `malloc`'d
  memory when the consumer can hold the generic or a borrowed pointer.
- **String interning:** Intern bounded, long-lived strings (names, IDs,
  paths) into `cfg->gb` with `fyai_ctx_keep_str()`. Never intern per-turn,
  per-request, per-call, or per-event strings, and never intern tokens or
  secrets (`fyai_secret_clear()` zeroes heap buffers; builders do not). Keep
  ephemeral values as copies or in an object-owned builder (`job->call_gb`,
  `p->gb`). Keep mutable buffers, environment strings, and strings passed to
  threads, forked children, curl, or the transport process as independent
  copies.
- **Process-wide caches:** Cached values (such as parsed embedded schemas)
  must live in their own dedicated builder, never in the first caller's
  builder.

## Preferred helpers and macro limits

- Use `fy_is_*()` predicates and `fy_empty()`. Retain `fy_generic_is_int()`,
  `fy_generic_is_float()`, and `fy_generic_is_bool()` when C range checks are
  required.
- Use `fy_foreach()`, `fy_foreach_key_value()`, and `fy_foreach_idx_item()`
  instead of manual index loops; `fy_any_equal(v, "a", "b")` instead of
  chained `fy_equal()` calls; and `fy_str(v)` (returns `NULL` for
  `fy_invalid`), `fy_number(v, dflt)`, and `fy_str_empty(s)`.
- Build formatted strings with `fy_stringf(gb, ...)` and `fy_join(gb, ...)`.
  When you need a stable `const char *`, use
  `fy_gb_intern_string(gb, fy_sprintfa(...))`.
- Prefer `fy_mapping(gb, ...)`, `fy_sequence(gb, ...)`, and the other short
  forms over `fy_gb_*()` (`fy_gb_internalize()` and `fy_gb_intern_string()`
  have no short forms).
- **Macro nesting limit:** Never nest `fy_mapping()`, `fy_sequence()`,
  `fy_assoc()`, or `fy_get()` more than one level deep. Macro expansion grows
  exponentially (three levels produced 80 MB of preprocessed C and OOM-killed
  CI). Assign inner expressions to local variables, and verify with `-E` if
  expansion size is in doubt.

## Empty strings and zero-initialization

An empty-string generic is a string, not null; the YAML emitter must serialize
it as `""`. Keep empty-string configuration keys typed as `type: string` in
`data/config.schema.yaml` rather than allowing `null` to mask emitter bugs.

Zero-initialized memory is **not** `fy_invalid` (all-zero bits can represent
an empty sequence). After `fyai_setup()` zeroes `struct fyai_ctx`, explicitly
initialize every `fy_generic` field.
