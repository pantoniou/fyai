# Persistent state, branches, and media

See `doc/branching.md` for the branching model and `doc/media.md` for
attachment storage and wire encoding.

## Arena root and branch store

```text
{fyai: 3, HEAD, branches}
branches/<name>: {head, updated, op, from, prev, store}
store: {config, catalog, created, cwd, description, agent, import, ...}
```

- Each branch entry is an immutable reflog node. Its `store` is an open
  mapping holding slowly changing per-branch state (configuration, catalogue,
  skills, provenance). Add new branch-scoped state there—never as sidecar
  files or top-level root keys. Version 2 roots are unsupported.
- Construct `store` with `fyai_branch_store_build()`, which preserves unknown
  keys and reuses the existing arena object when unchanged. On CAS retry,
  merge `store` with `fyai_branch_store_merge()`; divergent edits to the same
  path conflict according to `branch/on_conflict` and report the conflicting
  path.
- `fyai_publish_root()` must go through `fyai_publish_state()`; do not add a
  second reconciliation path. Publish, reconciliation, and
  `fyai_branches_refresh()` all update `ctx->branch_prev` from the adopted
  root.
- On publish failure, the diagnostic must name the branch and distinguish a
  CAS race from a state-construction error.
- Adding a new root key requires updating build, decode, validation, reflog
  truncation, and CAS merge. GC bounds both root and branch-entry `prev`
  chains.

## Branches and references

- Branch names encode hierarchy. Accept only symbolic references (`<branch>`,
  `<branch>~N` for stored turns, `<branch>^^`, `<branch>@{N}`). Never expose
  or accept raw numeric object references because GC relocates arena objects.
- `--branch`, `-b`, and `$FYAI_BRANCH` override the target branch for a single
  invocation; only `checkout` updates stored `HEAD`. Keep `ctx->branch`
  distinct from `ctx->head_branch`.
- An interactive invocation without an explicit branch creates a `session/`
  branch inheriting configuration from the most recently updated branch in the
  current directory (falling back to `HEAD`). `ctx->session_unstored` tracks
  it until its first exchange is published.
- Record the reflog operation with `fyai_branch_op_set()`; publish consumes
  it.
- Resolve a branch start point (conversation and configuration together) with
  `fyai_resolve_ref_state()`.
- `--root` is strictly read-only: reject all mutations. Treat the root handle
  as untrusted input—walk the reflog comparing raw values, shape-check each
  entry, validate the matched root completely, and verify each link with
  `fyai_branch_entry_contained()`.

## Merge and rebase

Walk turn chains with `fyai_turn_foreach()` (bounded and cycle-checked).
Validate a root before the peek path dereferences any link. Conversations are
append-only: joins operate on complete exchanges so every prompt stays paired
with its response. `rebase` replays local exchanges after theirs; `merge`
interleaves exchanges by reflog timestamp (microseconds). Retain a single
system prompt and locate the merge base by stored generic identity. After a
lost CAS, retry automatically if only unrelated branches changed; otherwise
apply `branch/on_conflict`.

## Attachments and media

Supported image formats are PNG, JPEG, GIF, and WebP (`doc/media.md`).

- Image bytes live in the arena as a binary string generic (`data`) inside the
  message's image part. Do not keep duplicate copies outside the arena.
- `content` is a plain string for text-only messages; otherwise it is a
  sequence of parts: `{type: text, text}`, `{type: image, media_type, digest,
  width, height, bytes, data, name}`, and file parts
  `{type: text, text, file, bytes, lines}`.
- Never walk `content` manually. Use `fyai_media_text()` (text only),
  `fyai_media_parts()` (images), `fyai_media_model_text()` (model-facing
  text), and `fyai_media_text_references()` (human-facing text).
- Serialize binary image parts to YAML with `FYOPEF_BINARY_BASE64`; do not
  base64-encode bytes manually. Reconstruct imported image parts with
  `fyai_media_import_content()`.
- Each provider grammar produces its wire encoding through its `image_part`
  operation. Image capability is derived from `image` in the model's
  `modalities` list.
- Attachments enter only through explicit user syntax (`@PATH`, `/attach`,
  `/image add|paste`, `--image`). `fyai_media_take_mentions()` parses only the
  user-typed line. `fyai_make_user_message()` consumes pending attachments;
  programmatic messages must use `fyai_make_instruction_message()`.
- Run the clipboard paste helper in a sanitized child process with a timeout.
