/*
 * fyai_config.h - layered configuration loading for fyai
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_CONFIG_H
#define FYAI_CONFIG_H

#include <libfyaml/libfyaml-generic.h>

#include "fyai.h"
#include "fyai_yaml_flags.h"

/*
 * Emit flags for every human-editable YAML document fyai writes back out
 * (config export, the config edit tempfile). FYOPEF_OUTPUT_COMMENTS
 * reproduces the comments captured by FYAI_YAML_PARSE_FLAGS.
 */
#define FYAI_YAML_EMIT_FLAGS \
	(FYOPEF_DISABLE_DIRECTORY | FYOPEF_MODE_YAML_1_2 | \
	 FYOPEF_STYLE_PRETTY | FYOPEF_WIDTH_INF | FYOPEF_OUTPUT_COMMENTS | \
	 FYOPEF_BINARY_BASE64)

/*
 * Load layered configuration into @cfg.
 *
 * Up to three config files are consulted: the user config
 * ($XDG_CONFIG_HOME/fyai/config.yaml, else $HOME/.config/fyai/config.yaml),
 * the repository config (nearest .fyai/config.yaml walking up from cwd), and
 * an explicit @cli_config path given on the command line. The explicit file
 * is the most specific file layer (it overrides the user and repository
 * files) and, unlike the discovered files, must exist when named.
 *
 * Each layer sets top-level keys (`model`, `system_prompt`, `api_key` as a
 * `{ type: env, value: NAME }` mapping, ...) and the nested `display:` group.
 * The `model` may carry a `provider/` prefix; the catalogue resolves it to a
 * provider endpoint/grammar/wire-id later, in fyai_config_setup.
 *
 * Layers are applied lowest-to-highest precedence:
 *
 *   1. whatever @cfg already holds (built-in defaults / environment)
 *   2. top-level config keys (user file, then repository, then explicit)
 *
 * If @cli_env is non-NULL it names a .env file (KEY=VALUE / export KEY=VALUE,
 * optionally quoted, no variable substitution). Only variables fyai actually
 * uses are exported into the environment: the OPENAI_* names it reads
 * directly plus every variable referenced by a `{ type: env, value: NAME }`
 * mapping in the configs. It is applied before secrets are resolved.
 *
 * Command-line options are applied by the caller after this returns and
 * therefore take precedence over every file layer.
 *
 * Strings stored into @cfg point into @gb and remain valid for the
 * builder's lifetime; @gb must outlive any use of @cfg.
 *
 * Returns 0 on success (including when no config file exists), -1 on a
 * hard error such as a malformed file.
 */
int fyai_config_load(struct fyai_cfg *cfg,
		     const char *cli_config, const char *cli_env);

int fyai_config_set(struct fyai_ctx *ctx, const char *key, const char *value);
int fyai_config_set_generic(struct fyai_ctx *ctx, const char *key,
			    fy_generic value);
int fyai_config_delete(struct fyai_ctx *ctx, const char *key);
int fyai_apply_config_ops(struct fyai_ctx *ctx);
int fyai_config_import(struct fyai_ctx *ctx, const char *path);
/*
 * Store an empty configuration on the branch, so every key takes the default
 * of the schema, and drop the settings of this session. Returns 0, or -1 with
 * a diagnostic.
 */
int fyai_config_reset(struct fyai_ctx *ctx);
/*
 * Store the configuration that the branch had @n changes ago. The ref log is
 * walked back, and each entry whose configuration differs from the one after
 * it is a change: an entry that moved only the head is not. The undo is a
 * change itself, so a second undo of 1 returns to where the first started.
 * *@foundp receives the changes found. Returns 0, or -1 with a diagnostic.
 */
int fyai_config_undo(struct fyai_ctx *ctx, long long n, long long *foundp);
int fyai_config_export(struct fyai_ctx *ctx, const char *path);

struct fyai_config_edit_request;
struct fyai_config_edit_request *
fyai_config_edit_submit(struct fyai_ctx *ctx);
/* The same request for the catalogue of the branch. */
struct fyai_config_edit_request *
fyai_catalog_edit_submit(struct fyai_ctx *ctx);
void fyai_config_edit_cancel(struct fyai_config_edit_request *request);
bool fyai_config_edit_done(
		const struct fyai_config_edit_request *request);
int fyai_config_edit_collect(
		const struct fyai_config_edit_request *request);
void fyai_config_edit_destroy(struct fyai_config_edit_request *request);
int fyai_config_edit(struct fyai_ctx *ctx);
int fyai_catalog_edit(struct fyai_ctx *ctx);

/*
 * Rebuild the live derived config cache from the arena config after an
 * in-session mutation (/config set|delete|edit|import). Re-merges config_doc
 * from the freshly published arena_config, re-runs the apply_config pass,
 * reloads the markdown styling, and re-resolves the model, so a REPL config
 * change takes effect immediately instead of only on the next process.
 */
int fyai_config_rederive(struct fyai_ctx *ctx);
/* Report a literal display/focus_bg the theme's text cannot be read on.
 * Call it after the style is loaded: it reads the resolved variant. */
void fyai_config_focus_bg_check(struct fyai_cfg *cfg);

/*
 * Adopt the opened arena configuration as the base while preserving the
 * explicit configuration and command-line overlays prepared for this run.
 */
int fyai_config_adopt_arena(struct fyai_ctx *ctx);

/* Make the catalogue of the branch the catalogue of this run. */
int fyai_config_adopt_catalog(struct fyai_ctx *ctx);

/* Apply one configuration overlay to the derived cache. */
int fyai_config_apply(struct fyai_cfg *cfg, fy_generic overlay);

/*
 * Re-derive the read-only `catalog:` block on @config_doc: the full models[]
 * entry for the document's `model` (display_name, context_window,
 * capabilities, open_source, ...) plus `canonical_provider`. Removed
 * entirely when the model is unknown to @catalog. Used both on every config
 * commit path (via config_doc_sanitize) and by `catalog import`, which must
 * re-sync the existing arena config against the newly ingested catalogue.
 */
fy_generic fyai_config_sync_catalog(struct fy_generic_builder *gb,
				    fy_generic catalog, fy_generic config_doc);

fy_generic fyai_config_validate_report(struct fyai_cfg *cfg, fy_generic doc,
				       const char *origin);
int fyai_config_validate_document(struct fyai_cfg *cfg, fy_generic doc,
				       const char *origin);
/*
 * Report every problem in a validation report as a single diagnostic. An
 * invalid config is one failure however many things are wrong with it: raised
 * one by one, all but the first would be demoted behind it and lost.
 */
void fyai_config_report_problems(struct fyai_cfg *cfg, fy_generic report);

/*
 * The vendored config document JSON Schema (data/config.schema.yaml,
 * embedded at build time), parsed once into a builder that lives as long as
 * the process; @gb is not used. Structural/type/enum
 * validation only, over and above fyai_config_validate_report's semantic
 * checks - see fyai_schema.h.
 */
fy_generic fyai_config_schema(struct fy_generic_builder *gb);

/*
 * Validate @doc against fyai_config_schema(), printing problems to stderr
 * (fyai_schema_report_print convention). Returns 0 when it matches.
 */
int fyai_config_validate_schema(struct fyai_cfg *cfg, fy_generic doc,
				const char *origin);

void fyai_config_set_defaults(struct fyai_cfg *cfg);

/*
 * Discover repo-scoped instruction files (AGENTS.md/CLAUDE.md) from the
 * global config dir and the project root down to the cwd. Returns a malloc'd
 * combined document (caller frees) or NULL when none exist.
 * Files with the same BLAKE3 content hash are included once.
 */
char *fyai_project_instructions(void);
char *fyai_discover_project_root(void);
/* The project root at or above the directory @dir, or NULL. The caller frees it. */
char *fyai_discover_project_root_from(const char *dir);

/*
 * Resolve `model` against the effective catalogue (provider pin, endpoint,
 * wire id, capability check, max_tokens default, provider env api-key
 * fallback). Re-runnable for a mid-session model switch once the caller
 * clears api_url/provider (and api_key unless explicit).
 */
int fyai_config_resolve_model(struct fyai_cfg *cfg);

/*
 * Make @out a copy of @cfg that addresses the usage endpoint of provider
 * @name. A key of @cfg goes to @out only when @name is the provider of @cfg.
 * Return 1, 0 if @name has no usage endpoint, or -1 with a diagnostic.
 */
int fyai_config_usage_target(const struct fyai_cfg *cfg, const char *name,
			     struct fyai_cfg *out);

/* The conventional key variable of a provider, such as OPENAI_API_KEY. */
const char *fyai_config_provider_env_key(struct fy_generic_builder *gb,
					 const char *name);

/* Disable or reject the options that the grammar or the endpoint cannot carry. */
int fyai_config_grammar_gate(struct fyai_cfg *cfg);

int fyai_config_setup(struct fyai_cfg *cfg, int argc, char *argv[]);

/*
 * Queue a --set of @key for this invocation, before the configuration loads.
 * A @quoted value is a string; else it is parsed as a YAML flow value. The
 * change is not stored.
 */
int fyai_config_queue_set(struct fyai_cfg *cfg, const char *key,
			  const char *value, bool quoted);
/* Replace this invocation after its context has closed. Return on error. */
int fyai_config_reload_exec(struct fyai_cfg *cfg);
void fyai_config_cleanup(struct fyai_cfg *cfg);

/*
 * Select the branch that cfg->cmd.args.resume names before the configuration
 * loads. With none, the picker selects in the session.
 */
int fyai_config_select_resume(struct fyai_cfg *cfg);

/*
 * Confine the tools of @cfg by the sandbox profile @name, as `/session sandbox profile`
 * does for a session, and enable the sandbox. Returns 0, or -1 after it reported
 * that the profile is not defined or not valid.
 */
int fyai_config_sandbox_select(struct fyai_cfg *cfg, const char *name);

/*
 * The transport isolation that @cfg asks for: `agent/transport_isolation`, or
 * the level of a sandbox layer when that key is `none`. A layer cannot turn the
 * transport off.
 */
const char *fyai_config_transport_isolation(const struct fyai_cfg *cfg);

/*
 * Report once, as a warning, a network operation that the sandbox policy names
 * and the kernel cannot restrict. Call it when a process starts to run and when
 * the sandbox profile changes; it says nothing again for the same profile. A tool
 * child and a sub-agent say nothing.
 */
void fyai_config_sandbox_report(struct fyai_ctx *ctx);

/*
 * Set @key to @value in the session layer of the configuration: this session
 * uses it, and nothing stores it. The merged document is checked against the
 * schema first; a failure changes nothing. Returns 0, or -1 with the cause
 * raised.
 */
int fyai_config_session_set(struct fyai_ctx *ctx, const char *key,
			    fy_generic value);

/*
 * The same for any @key: the invocation owns the value, as a protocol front
 * end owns the settings its client gives. A session command uses it only in
 * the client of a remote session, which stores nothing; else it changes only
 * the keys that a session may change for itself.
 */
int fyai_config_invocation_set(struct fyai_ctx *ctx, const char *key,
			       fy_generic value);

/*
 * True when a session changes @path for itself: the schema marks the key, or
 * a group above it, with `x-fyai-scope: session`.
 */
bool fyai_config_session_scoped(const char *path);

/*
 * Decode the segment of @len bytes at @s of a slash path into @out, as
 * fy_gb_path_split() reads it: "~1" is '/' and "~0" is '~', the escapes of
 * JSON Pointer. Returns the length, or -1 for any other '~' or a segment
 * that does not fit @size.
 */
int fyai_path_segment_decode(const char *s, size_t len, char *out,
			     size_t size);

/*
 * @path with @key appended as one segment, escaped so that a '/' or a '~'
 * in the key splits back to it; built in @gb, NULL when it cannot be.
 */
const char *fyai_path_join(struct fy_generic_builder *gb, const char *path,
			   const char *key);

/*
 * Check @doc as the configuration of a branch: the schema and the semantic
 * rules. On success *@docp becomes the form that a commit stores, with the
 * derived model_info, and the result is an empty sequence; otherwise the
 * result is the sequence of problems. Nothing is reported.
 */
fy_generic fyai_config_check(struct fyai_cfg *cfg, fy_generic *docp);

/*
 * Make @layer the session layer, after a check of it over the configuration
 * in force, and derive the run from the result. A layer that fails the
 * check is reported and changes nothing.
 */
int fyai_config_session_layer_adopt(struct fyai_ctx *ctx, fy_generic layer);

/* Whether @layer passes the check of fyai_config_session_layer_adopt(). */
bool fyai_config_session_layer_valid(struct fyai_ctx *ctx, fy_generic layer);

/*
 * What the model can do with a configuration key, from `x-fyai-model` of the
 * schema. A lower value is stricter, so the strictest of several is the least.
 */
enum fyai_model_access {
	FYAI_MODEL_HIDDEN,	/* no read and no change */
	FYAI_MODEL_READ,	/* read only */
	FYAI_MODEL_REVIEW,	/* a change waits for the user */
	FYAI_MODEL_WRITE,	/* fyai applies a change at once */
};

/* The name of @access, as the schema writes it. */
const char *fyai_model_access_name(enum fyai_model_access access);

/* The access that the string @v names, or -1. */
int fyai_model_access_parse(fy_generic v);

/*
 * The access of @path: the nearest `x-fyai-model` on the path. A key below
 * the last node that the schema names inherits from that node. A path with
 * no value on it is hidden.
 */
enum fyai_model_access fyai_config_model_access(const char *path);

/*
 * The strictest access of @path and of every node of the schema below it: a
 * change that replaces the value at @path touches each of them.
 */
enum fyai_model_access fyai_config_model_access_tree(const char *path);

/* The node of the configuration schema at the slash path @path. */
fy_generic fyai_config_schema_node(const char *path);

/*
 * Keep @path out of the project capture and the diffs of tool calls, as a
 * view/ignore rule does. A relative path is taken from the working directory;
 * the file need not exist. Return 0, or -1 with the cause in the diagnostics.
 */
int fyai_cfg_ignore_path(struct fyai_cfg *cfg, const char *path);

#endif
