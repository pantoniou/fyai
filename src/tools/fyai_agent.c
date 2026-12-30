/* SPDX-License-Identifier: MIT */
#include <stdbool.h>

#include <curl/curl.h>

#include <libfyaml.h>

#include "fyai_trace.h"
#include "fyai_sink.h"
#include "fyai.h"
#include "fyai_agent.h"
#include "fyai_grammar.h"
#include "fyai_sandbox.h"
#include "fyai_skill.h"
#include "fyai_agents.h"
#include "fyai_uitranscript.h"
#include "fyai_ui.h"
#include "fyai_prof.h"
#include "fyai_turn.h"
#include "fyai_output.h"
#include "fyai_event.h"
#include "fyai_inbox.h"
#include "fyai_subagents_source.h"
#include "fyai_pending.h"
#include "fyai_jsonrpc.h"
#include "fyai_provider.h"
#include "fyai_catalog.h"
#include "fyai_branch.h"
#include "fyai_config.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "fyai_tool_registry.h"
#include "fyai_auth.h"
#include "fyai_schema.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FYAI_MODULE FYAIEM_UNKNOWN

/* A persona that ended without its result is asked for it this often. */
#define AGENT_RESULT_NUDGES	2

const char fyai_agent_system_prompt[] =
	"You are a fyai sub-agent: an autonomous coding assistant delegated a "
	"single, self-contained task. Work in the current workspace using the "
	"tools available to you. Use apply_patch for manual code edits. Do not "
	"create or edit files with exec_command, Python, or other shell write "
	"tricks; formatting commands and bulk mechanical rewrites are exempt. "
	"Investigate before acting, make the smallest change that satisfies the "
	"task, and verify your work. Use ask_parent when a decision requires "
	"the delegating agent; it can ask the user when needed. Otherwise decide "
	"with sensible defaults and state any assumptions. When the task is "
	"complete, stop and reply with a concise final report of what you did "
	"and what you found; that report is your entire return value.";

static const char fyai_agent_user_system_prompt[] =
	"You are a fyai sub-agent: an autonomous coding assistant delegated a "
	"single, self-contained task. Work in the current workspace using the "
	"tools available to you. Use apply_patch for manual code edits. Do not "
	"create or edit files with exec_command, Python, or other shell write "
	"tricks; formatting commands and bulk mechanical rewrites are exempt. "
	"Investigate before acting, make the smallest change that satisfies the "
	"task, and verify your work. Use ask_user when a decision truly requires "
	"the user. Otherwise decide with sensible defaults and state any "
	"assumptions. When the task is complete, stop and reply with a concise "
	"final report of what you did and what you found; that report is your "
	"entire return value.";

bool fyai_agent_delegated(const struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->cfg->agent_child)
		return false;
	return ctx->jobs->rpc || ctx->cfg->agent_rpc;
}

static fy_generic fyai_agent_final_text(struct fyai_ctx *ctx, fy_generic turn)
{
	fy_generic msgs, m, role, type, text;
	size_t n, i;

	msgs = fy_get(turn, "messages");
	n = fy_len(msgs);
	for (i = n; i-- > 0; ) {
		m = fy_get(msgs, i);
		role = fy_get(m, "role");
		type = fy_get(m, "type");
		if (fy_equal(role, "assistant") || fy_equal(type, "message")) {
			text = fyai_item_text(ctx, m);
			if (fy_is_string(text))
				return text;
			break;
		}
	}
	return fy_gb_internalize(ctx->transient->gb, fy_value(""));
}

/* Return the configured personas. */
static fy_generic fyai_agent_personas(struct fyai_ctx *ctx)
{
	return fy_get(fy_get(ctx->cfg->config_doc, "agent"), "personas",
		      fy_invalid);
}

/* The names of the configured personas, as "a, b, c", for a diagnostic. */
static char *fyai_agent_persona_names(struct fyai_ctx *ctx)
{
	fy_generic personas, key;
	const char *name;
	char *next, *out;
	size_t len, name_len;

	personas = fyai_agent_personas(ctx);
	if (!fy_is_mapping(personas))
		return strdup("none configured");
	out = NULL;
	len = 0;
	fy_foreach(key, personas) {
		name = fy_castp(&key, "?");
		name_len = strlen(name);
		next = realloc(out, len + (len ? 2 : 0) + name_len + 1);
		if (!next) {
			free(out);
			return NULL;
		}
		out = next;
		if (len) {
			memcpy(out + len, ", ", 2);
			len += 2;
		}
		memcpy(out + len, name, name_len + 1);
		len += name_len;
	}
	return out ? out : strdup("none configured");
}

/* Add the grants of the grammar of @cfg to @grants, each path once. */
static int agent_grants_add(struct fyai_ctx *ctx, const struct fyai_cfg *cfg,
			    struct fyai_sandbox_path **grants, size_t *n)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_sandbox_path *more;
	enum fyai_sandbox_mode mode;
	fy_generic grant;
	const char *path;
	size_t i;
	bool known;

	fy_foreach(grant, fyai_grammar_sandbox_grants(cfg, gb)) {
		path = fy_get(grant, "path", "");
		fyai_error_check(ctx, path[0] == '/' &&
				 !fyai_sandbox_mode_parse(fy_get(grant, "mode", ""),
							  &mode), err,
				 "the %s grammar states a bad sandbox grant '%s'",
				 fyai_grammar(cfg)->name, path);
		known = false;
		for (i = 0; i < *n; i++)
			known |= !strcmp((*grants)[i].path, path);
		if (known)
			continue;
		more = realloc(*grants, (*n + 1) * sizeof(**grants));
		fyai_error_check(ctx, more, err, "out of memory");
		*grants = more;
		more[*n].path = strdup(path);
		more[*n].mode = mode;
		fyai_error_check(ctx, more[*n].path, err, "out of memory");
		(*n)++;
	}
	return 0;
err:
	return -1;
}

int fyai_agent_runtime_grants(struct fyai_ctx *ctx,
			      struct fyai_sandbox_path **out, size_t *n)
{
	fy_generic personas = fy_get(fy_get(ctx->cfg->config_doc, "agent"),
				     "personas", fy_invalid);
	struct fyai_diag *diag = ctx->cfg->diag;
	fy_generic key, persona;
	struct fyai_cfg pc;
	int rc;

	*out = NULL;
	*n = 0;
	if (agent_grants_add(ctx, ctx->cfg, out, n))
		goto err;
	if (!fy_is_mapping(personas))
		return 0;
	fy_foreach_key_value(key, persona, personas) {
		if (!fy_is_mapping(persona))
			continue;
		/* A persona that does not resolve fails when a sub-agent uses it. */
		ctx->cfg->diag = NULL;
		rc = fyai_agent_persona_cfg(ctx, persona, false, &pc);
		ctx->cfg->diag = diag;
		if (rc)
			continue;
		if (agent_grants_add(ctx, &pc, out, n))
			goto err;
	}
	return 0;
err:
	fyai_agent_runtime_grants_free(*out, *n);
	*out = NULL;
	*n = 0;
	return -1;
}

void fyai_agent_runtime_grants_free(struct fyai_sandbox_path *grants, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		free((char *)grants[i].path);
	free(grants);
}

/*
 * Resolve a persona on a shallow copy of the configuration of @ctx and store
 * the result in @out. fyai_config_apply() must handle each field that must not
 * keep the parent value. Forks keep the parent model. The configuration of
 * @ctx does not change.
 */
int fyai_agent_persona_cfg(struct fyai_ctx *ctx, fy_generic persona,
			   bool fork_mode, struct fyai_cfg *out)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_cfg tmp;
	fy_generic model, overlay, thinking;
	fy_generic target;
	const char *model_text, *model_slash, *target_name;
	size_t prefix_len;
	bool reset_api_url;
	int rc;

	tmp = *cfg;
	tmp.reasoning_optional = true;
	overlay = persona;
	if (fork_mode)
		overlay = fy_disassoc(ctx->transient->gb, overlay, "model");
	thinking = fy_get(persona, "thinking", fy_invalid);
	if (fy_generic_is_bool(thinking))
		overlay = fy_assoc(ctx->transient->gb, overlay,
			fy_value(ctx->transient->gb, "display"),
			fy_mapping(ctx->transient->gb, "thinking", thinking));
	model = fy_get(overlay, "model", fy_invalid);
	reset_api_url = !fy_is_invalid(fy_get(overlay, "api", fy_invalid));

	model_text = fy_castp(&model, "");
	model_slash = strchr(model_text, '/');

	if (!fy_str_empty(model_text)) {
		/*
		 * A qualified model names its provider. An unqualified model
		 * resolves to a provider through the catalogue.
		 */
		if (model_slash) {
			prefix_len = model_slash - model_text;
			if (!cfg->provider ||
			    strncmp(model_text, cfg->provider, prefix_len) ||
			    cfg->provider[prefix_len])
				reset_api_url = true;
		} else {
			target = fyai_catalog_provider_for_model(
				fyai_catalog_effective(cfg->catalog, cfg->gb),
				model_text, NULL);
			target_name = fy_get(target, "name", "");
			if (*target_name && (!cfg->provider ||
					     strcmp(target_name, cfg->provider)))
				reset_api_url = true;
		}
		/*
		 * The api_url of config_doc can be catalogue-derived. A provider
		 * or API change invalidates it. An api_url on the persona is
		 * explicit and fyai_config_apply() keeps it.
		 */
		if (reset_api_url &&
		    fy_is_invalid(fy_get(overlay, "api_url", fy_invalid)))
			tmp.api_url = NULL;
		if (fy_is_invalid(fy_get(cfg->config_doc, "max_tokens",
						 fy_invalid)))
			tmp.max_tokens = DEFAULT_MAX_TOKENS;
		if (!tmp.api_key_explicit)
			tmp.api_key = NULL;
	}
	rc = fyai_config_apply(&tmp, overlay);
	fyai_error_check(ctx, !rc, err,
			 "could not apply the sub-agent persona");

	if (!fy_str_empty(model_text)) {
		rc = fyai_config_resolve_model(&tmp);
		fyai_error_check(ctx, !rc, err,
				 "persona model '%s' cannot be resolved",
				 fy_castp(&model, ""));
		/* A qualified persona model is an explicit wire-model choice when
		 * its provider has no catalogue offering for the suffix. */
		if (model_slash && tmp.model &&
		    !strchr(tmp.model, '/') &&
		    !strcmp(tmp.model, model_slash + 1)) {
			target = fyai_catalog_provider(
				fyai_catalog_effective(tmp.catalog, tmp.gb),
				fy_sprintfa("%.*s", (int)(model_slash - model_text),
					    model_text));
			if (fy_is_invalid(fyai_catalog_offering(target,
						model_slash + 1, NULL)))
				tmp.model = fy_gb_intern_string(tmp.gb,
								model_text);
		}
	}
	*out = tmp;
	return 0;

err:
	return -1;
}

/* Apply a persona to the configuration of @ctx. */
static int fyai_agent_persona_apply(struct fyai_ctx *ctx, fy_generic persona,
				    bool fork_mode)
{
	struct fyai_cfg tmp;
	int rc;

	rc = fyai_agent_persona_cfg(ctx, persona, fork_mode, &tmp);
	if (!rc)
		*ctx->cfg = tmp;
	return rc;
}

/* fy_delete_at_pathstr() fails for a key that is not present. */
static fy_generic config_drop_keys(struct fy_generic_builder *gb, fy_generic doc,
				   const char * const *keys, size_t count)
{
	size_t i;

	for (i = 0; i < count && fy_is_valid(doc); i++) {
		if (fy_is_valid(fy_get_at_pathstr(gb, doc, keys[i])))
			doc = fy_delete_at_pathstr(gb, doc, keys[i]);
	}
	return doc;
}

/*
 * Adopt the configuration stored on the sub-agent branch. It holds the
 * provider and model that the earlier delegation resolved. Without it the
 * revived agent derives the endpoint from the parent branch.
 */
static int fyai_agent_revive_config(struct fyai_ctx *ctx, fy_generic stored)
{
	static const char * const endpoint_keys[] = { "api", "api_url" };
	static const char * const parent_keys[] = { "model", "api", "api_url" };
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic stored_model;
	const char *model_text, *slash, *bare;
	int rc;

	if (!fy_is_valid(stored))
		return 0;
	ctx->bstate->config = stored;
	stored_model = fy_get(stored, "model", fy_invalid);
	model_text = fy_castp(&stored_model, "");
	slash = strrchr(model_text, '/');
	bare = slash ? slash + 1 : model_text;
	/*
	 * The stored model takes precedence over the parent model, API and
	 * endpoint. Drop those keys so the endpoint derives from the catalogue
	 * for the stored model. fyai_config_apply() keeps an endpoint and a key
	 * that the document does not set, so clear the derived ones.
	 */
	if (*model_text && (!cfg->model || strcmp(bare, cfg->model))) {
		ctx->bstate->config = config_drop_keys(ctx->arena->gb, ctx->bstate->config,
				endpoint_keys, ARRAY_SIZE(endpoint_keys));
		cfg->config_doc = config_drop_keys(cfg->gb, cfg->config_doc,
				parent_keys, ARRAY_SIZE(parent_keys));
		fyai_error_check(ctx, fy_is_valid(ctx->bstate->config) &&
				 fy_is_valid(cfg->config_doc), err,
			"could not drop the parent endpoint for the revived sub-agent");
		cfg->api_url = NULL;
		if (!cfg->api_key_explicit)
			cfg->api_key = NULL;
	}
	rc = fyai_config_adopt_arena(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not adopt the sub-agent branch configuration");
	return 0;

err:
	return -1;
}

int fyai_agent_spawn_config(struct fyai_ctx *ctx, fy_generic spawn)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic config, variant;
	int rc;

	config = fy_get(spawn, "config", fy_invalid);
	variant = fy_get(spawn, "theme_variant", fy_invalid);
	if (cfg->agent_pty && fy_any_equal(variant, "dark", "light"))
		cfg->theme_variant = fy_gb_intern_string(cfg->gb,
						fy_castp(&variant, ""));
	fyai_error_check(ctx, fy_is_mapping(config), err,
			 "the sub-agent spawn state has no configuration");
	/* fyai_config_validate_document() reports the problems it finds. */
	rc = fyai_config_validate_document(cfg, config,
					   "sub-agent configuration");
	if (rc)
		goto err;
	cfg->config_doc = fy_gb_internalize(cfg->gb, config);
	fyai_error_check(ctx, fy_is_valid(cfg->config_doc), err,
			 "could not store the parent configuration");
	rc = fy_is_valid(ctx->bstate->config) ? fyai_config_adopt_arena(ctx) :
					      fyai_config_rederive(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not adopt the parent configuration");
	return 0;

err:
	return -1;
}

/* Adopt the parent's branch configuration and published fork point. */
static int fyai_agent_spawn_adopt(struct fyai_ctx *ctx, fy_generic spawn)
{
	struct fyai_branch b;
	struct fyai_root r;
	fy_generic branch_config, fork, fork_branch, root, catalog, skills;
	const char *branch;
	fy_generic_value head, catalog_v, skills_v;
	int rc;

	fyai_error_check(ctx, fy_is_mapping(spawn), err,
			 "the sub-agent spawn state is not a mapping");

	branch_config = fy_get(spawn, "branch_config", fy_invalid);
	if (fy_is_mapping(branch_config)) {
		ctx->bstate->config = fy_gb_internalize(ctx->arena->gb, branch_config);
		fyai_error_check(ctx, fy_is_valid(ctx->bstate->config), err,
				 "could not store the parent branch configuration");
	}
	catalog_v = fy_get(spawn, "branch_catalog", fy_invalid_value);
	if (catalog_v != fy_invalid_value && catalog_v != fy_null_value) {
		catalog = (fy_generic){ .v = catalog_v };
		fyai_error_check(ctx, fyai_arena_mapping_contained(
					ctx->arena->durable_allocator, catalog), err,
				 "the parent catalogue is not in the arena");
		ctx->bstate->catalog = catalog;
	}
	skills_v = fy_get(spawn, "branch_skills", fy_invalid_value);
	if (skills_v != fy_invalid_value && skills_v != fy_null_value) {
		skills = (fy_generic){ .v = skills_v };
		fyai_error_check(ctx, fyai_arena_mapping_contained(
					ctx->arena->durable_allocator, skills), err,
				 "the parent skills are not in the arena");
		ctx->bstate->skills = skills;
	}
	rc = fy_is_valid(ctx->bstate->config) ? fyai_config_adopt_arena(ctx) :
					      fyai_config_rederive(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not adopt the parent configuration");
	rc = fyai_auth_resolve(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not resolve the credentials of the parent");

	fork = fy_get(spawn, "fork", fy_invalid);
	if (!fy_is_mapping(fork)) {
		ctx->turn->last_message = fy_invalid;
		return 0;
	}
	fork_branch = fy_get(fork, "branch", fy_invalid);
	branch = fy_castp(&fork_branch, "");
	head = fy_get(fork, "head", fy_invalid_value);
	fyai_error_check(ctx, *branch && head != fy_invalid_value, err,
			 "the sub-agent fork point is incomplete");
	root = fyai_root_find_head(ctx->arena->durable_allocator, ctx->arena->refs_head,
				   branch, head);
	if (fy_is_invalid(root)) {
		fyai_agent_trace(ctx,
				 "fork head of '%s' is not "
				 "published; using the published head",
				 branch);
		return 0;
	}
	rc = fyai_root_decode(root, &r);
	fyai_error_check(ctx, rc >= 0 &&
			 fyai_branch_lookup(r.branches, branch, &b), err,
			 "could not read the fork point on '%s'", branch);
	ctx->turn->last_message = b.head;
	return 0;

err:
	return -1;
}

/*
 * A sub-agent whose parent has a tool gate asks that gate about each of its
 * calls, one tool/gate request for each call.
 */
struct agent_gate_ask {
	struct fyai_ctx *ctx;
	uint64_t id;
	size_t index;
	bool after;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *agent_gate_ask_ctx(const struct agent_gate_ask *o)
{
	return o->ctx;
}

static void agent_gate_answer(struct fyrpc_request *req, void *userdata)
{
	struct agent_gate_ask *ask = userdata;
	struct fyai_ctx *ctx = agent_gate_ask_ctx(ask);
	fy_generic r, v;

	r = fyrpc_request_ok(req) ? fyrpc_request_result(req) : fy_invalid;
	if (ask->after) {
		v = fy_get(r, "context", fy_invalid);
		fyai_tool_gate_done(ctx, ask->id, ask->index,
				    fy_castp(&v, ""), fy_get(r, "stop", false));
	} else if (fy_get(r, "allow", false)) {
		fyai_tool_gate_allow(ctx, ask->id, ask->index,
				     fy_get(r, "args", fy_invalid));
	} else if (fy_is_mapping(r)) {
		v = fy_get(r, "message", fy_invalid);
		fyai_tool_gate_deny(ctx, ask->id, ask->index, fy_castp(&v, ""),
				    fy_get(r, "stop", false));
	} else {
		fyai_tool_gate_deny(ctx, ask->id, ask->index,
				    "the parent did not decide on the tool call",
				    true);
	}
	fyrpc_request_destroy(req);
	free(ask);
}

static void agent_gate_ask(struct fyai_ctx *ctx, uint64_t id, size_t index,
			   bool after, fy_generic params)
{
	struct fyrpc_request *req = NULL;
	struct agent_gate_ask *ask;

	ask = calloc(1, sizeof(*ask));
	if (ask) {
		ask->ctx = ctx;
		ask->id = id;
		ask->index = index;
		ask->after = after;
		req = fyrpc_request_submit(ctx->jobs->rpc, "tool/gate", params,
					   fyrpc_conn_next_id(ctx->jobs->rpc),
					   false, agent_gate_answer, ask);
	}
	if (req)
		return;
	free(ask);
	fyai_error(ctx, "could not ask the parent about a tool call");
	if (after)
		fyai_tool_gate_done(ctx, id, index, NULL, false);
	else
		fyai_tool_gate_deny(ctx, id, index, "the parent could not be "
				    "asked about the tool call", true);
}

static void agent_gate_before(struct fyai_ctx *ctx, uint64_t id, size_t index,
			      fy_generic call, void *data)
{
	(void)data;
	agent_gate_ask(ctx, id, index, false,
		       fy_mapping(fyai_ctx_transient_gb(ctx),
				  "phase", "before", "call", call));
}

static void agent_gate_after(struct fyai_ctx *ctx, uint64_t id, size_t index,
			     fy_generic call, fy_generic result, bool ok,
			     void *data)
{
	(void)data;
	agent_gate_ask(ctx, id, index, true,
		       fy_mapping(fyai_ctx_transient_gb(ctx),
				  "phase", "after", "call", call,
				  "result", fyai_generic_or_null(result),
				  "ok", (_Bool)ok));
}

static const struct fyai_tool_gate_ops agent_gate_ops = {
	.before = agent_gate_before,
	.after = agent_gate_after,
};

/* Send each step of the turn to the parent. */
static void agent_step_relay(struct fyai_ctx *ctx, fy_generic turn, void *data)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic usage;
	int rc;

	(void)data;
	usage = fy_get(fyai_turn_meta(turn), "usage", fy_invalid);
	rc = fyrpc_notify(ctx->jobs->rpc, "turn/step", fy_mapping(gb,
		"messages", fy_get(turn, "messages", fy_seq_empty),
		"usage", fyai_generic_or_null(usage),
		"model", ctx->cfg->model ? ctx->cfg->model : ""));
	if (rc)
		fyai_warning(ctx, "could not send a step of the turn to the "
			     "parent");
}

/*
 * Reopen the arena and rebuild *@keep in the new transient builder. The
 * transient builder is parented by the arena builder, so both are replaced.
 * A builder of its own holds the value meanwhile.
 */
static int agent_reopen_keeping(struct fyai_ctx *ctx, fy_generic *keep)
{
	struct fy_generic_builder_cfg bcfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	struct fy_generic_builder *hold;
	fy_generic saved;
	int rc;

	hold = fy_generic_builder_create(&bcfg);
	fyai_error_check(ctx, hold, err_out,
			 "could not preserve the sub-agent call");
	saved = fy_gb_internalize(hold, *keep);
	fyai_error_check(ctx, fy_is_mapping(saved), err_hold,
			 "could not preserve the sub-agent call");
	fyai_cleanup_transient_builder(ctx);
	rc = fyai_arena_reopen(ctx);
	fyai_error_check(ctx, !rc, err_hold, "could not re-open the arena");
	rc = fyai_setup_transient_builder(ctx);
	fyai_error_check(ctx, !rc, err_hold,
			 "could not prepare sub-agent storage");
	*keep = fy_gb_internalize(ctx->transient->gb, saved);
	fyai_error_check(ctx, fy_is_mapping(*keep), err_hold,
			 "could not restore the sub-agent call");
	fy_generic_builder_destroy(hold);
	return 0;
err_hold:
	fy_generic_builder_destroy(hold);
err_out:
	return -1;
}

/*
 * Reopen the arena for the sub-agent call *@call and rebuild the call in the
 * new transient builder. The arena is mapped at the address of the old one,
 * which Fil-C releases when no frame points into it. Call this before the
 * functions that hold strings of the call run.
 */
int fyai_agent_reopen_for_call(struct fyai_ctx *ctx, fy_generic *call)
{
	int rc;

	rc = agent_reopen_keeping(ctx, call);
	if (!rc)
		ctx->bstate->reopened = true;
	return rc;
}

/* The state that the stages of a sub-agent run share. */
struct agent_run {
	fy_generic args;
	fy_generic name, description;
	fy_generic persona_v, persona, skill_v;
	fy_generic turn, report;
	bool revive;
	bool fork_mode;
};

/* Prepare the storage and select or revive the sub-agent branch. */
static int agent_run_branch(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_branch stored;
	int rc;

	if (!ctx->transient->gb) {
		rc = fyai_setup_transient_builder(ctx);
		fyai_error_check(ctx, !rc, err,
				 "could not prepare sub-agent storage");
	}

	/* The reopen sets the fork point: keep it when it already ran. */
	if (!ctx->bstate->reopened)
		ctx->turn->last_message = fy_invalid;

	/* Re-open the arena before the forked child writes to it. */
	if (ctx->bstate->agent_branch) {
		if (!ctx->bstate->reopened) {
			rc = agent_reopen_keeping(ctx, &r->args);
			if (rc)
				return -1;
		}
		/* An executed child adopts the state that its parent sent. */
		if (fy_is_mapping(ctx->astate->spawn)) {
			rc = fyai_agent_spawn_adopt(ctx, ctx->astate->spawn);
			fyai_error_check(ctx, !rc, err,
					 "could not adopt the parent state");
		}
		rc = fyai_ctx_set_branch(ctx, ctx->bstate->agent_branch);
		fyai_error_check(ctx, !rc, err,
				 "could not select the sub-agent branch");
		/* Add the sub-agent branch to subsequent trace records. */
		fyai_diag_trace_tag(fyai_ctx_diag(ctx),
				    ctx->bstate->agent_branch);
		/* Keep last_message as the fork point unless the call is fresh. */
		fyai_ctx_branch_prev_set(ctx, fy_invalid);
		ctx->bstate->desc = fy_invalid;
		ctx->bstate->agent = fy_invalid;
		/* Continue the stored conversation identified by this name. */
		r->revive = fyai_branch_lookup(ctx->bstate->branches,
					    ctx->bstate->agent_branch, &stored) &&
			 fy_is_valid(stored.head);
		if (r->revive) {
			fyai_ctx_branch_prev_set(ctx, stored.entry);
			ctx->bstate->desc = stored.description;
			ctx->bstate->agent = stored.agent;
			if (fy_is_valid(stored.catalog))
				ctx->bstate->catalog = stored.catalog;
			ctx->bstate->skills = stored.skills;
			ctx->turn->last_message = stored.head;
			rc = fyai_agent_revive_config(ctx, stored.config);
			fyai_error_check(ctx, !rc, err,
				"could not adopt the sub-agent branch configuration");
		}
	} else {
		r->fork_mode = false;
	}
	return 0;
err:
	return -1;
}

/* Resolve the persona, the skill model, the tools and the context mode. */
static int agent_run_persona(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic skill_model, allow_tools, context_v;
	char *persona_names;

	r->persona_v = fy_get(r->args, "persona", fy_invalid);
	r->persona = fy_is_string(r->persona_v) && *fy_castp(&r->persona_v, "") ?
		fy_get(fyai_agent_personas(ctx), r->persona_v, fy_invalid) :
		fy_invalid;
	if (fy_is_string(r->persona_v) &&
	    *fy_castp(&r->persona_v, "") &&
	    !fy_is_mapping(r->persona)) {
		persona_names = fyai_agent_persona_names(ctx);
		fyai_error(ctx, "no persona '%s'; configured: %s",
			   fy_castp(&r->persona_v, ""),
			   persona_names ? persona_names : "unknown");
		free(persona_names);
		return -1;
	}

	/*
	 * A skill that runs as a sub-agent can name a model, which overlays
	 * the persona, and the tools the sub-agent may call.
	 */
	r->skill_v = fy_get(r->args, "_fyai_skill", fy_invalid);
	skill_model = fy_get(r->skill_v, "model", fy_invalid);
	if (fy_is_string(skill_model)) {
		r->persona = fy_assoc(ctx->transient->gb,
				   fy_is_mapping(r->persona) ? r->persona : fy_map_empty,
				   "model", skill_model);
		fyai_error_check(ctx, fy_is_mapping(r->persona), err,
				 "could not apply the model of the skill");
	}
	allow_tools = fy_get(r->skill_v, "tools", fy_invalid);
	/* A persona can limit the tools; the tools of a skill replace them. */
	if (!fy_is_sequence(allow_tools))
		allow_tools = fy_get(r->persona, "tools", fy_invalid);
	if (fy_is_sequence(allow_tools)) {
		/* The configuration builder lives as long as the process. */
		ctx->toolspec->allow = fy_gb_internalize(cfg->gb, allow_tools);
		fyai_error_check(ctx, fy_is_sequence(ctx->toolspec->allow), err,
				 "could not keep the tools of the sub-agent");
	}

	/* The call overrides the persona's conversation mode. */
	context_v = fy_get(r->args, "context", fy_invalid);
	if (!fy_is_string(context_v))
		context_v = fy_get(r->persona, "context", fy_invalid);
	if (ctx->bstate->agent_branch)
		r->fork_mode = !fy_equal(context_v, "fresh");
	/* A revived agent keeps its existing conversation. */
	if (r->revive)
		r->fork_mode = false;
	else if (!r->fork_mode)
		ctx->turn->last_message = fy_invalid;
	r->name = fy_get(r->args, "name", fy_invalid);
	r->description = fy_get(r->args, "description", fy_invalid);
	return 0;
err:
	return -1;
}

/*
 * A persona with a result schema ends with a typed result: the schema is
 * the one of structured_output, the tool is offered whatever the tools of
 * the persona are, and the instructions say how to end.
 */
static int agent_result_setup(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic schema = fy_get(r->persona, "result_schema", fy_invalid);
	fy_generic allow = ctx->toolspec->allow, item;
	bool listed = false;

	if (fy_is_invalid(schema)) {
		if (cfg->tool_choice && strcmp(cfg->tool_choice, "auto") &&
		    strcmp(cfg->tool_choice, "none"))
			fyai_warning(ctx, "a persona that must call a tool "
				     "and has no result_schema ends only at "
				     "the tool loop limit");
		return 0;
	}
	if (!fy_is_mapping(schema) ||
	    fy_is_invalid(fyai_schema_validate(ctx->transient->gb, schema,
					       fy_null))) {
		fyai_error(ctx, "the result_schema of the persona is not a "
			   "JSON Schema that can be checked");
		return -1;
	}
	ctx->turn->output_schema = fy_gb_internalize(ctx->arena->gb, schema);
	if (fy_is_sequence(allow) && !fy_empty(allow)) {
		fy_foreach(item, allow)
			if (fy_equal(item, "structured_output"))
				listed = true;
		if (!listed)
			ctx->toolspec->allow = fy_gb_internalize(cfg->gb,
				fy_append(ctx->transient->gb, allow,
					  "structured_output"));
	}
	cfg->system_prompt = fy_gb_intern_string(cfg->gb, fy_sprintfa(
		"%s\n\nWhen the work is done, call structured_output with the "
		"result. That call is your return value, and it ends your "
		"work; a reply in text is not.",
		cfg->system_prompt ? cfg->system_prompt : ""));
	return 0;
}

/* Apply the child settings and put the task in the conversation. */
static int agent_run_setup(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct timespec t_intern;
	fy_generic task_v, skill_name, skill_args;
	const char *task;
	int rc;

	/* Apply child settings after the arena restores branch configuration. */
	cfg->agent_child = true;
	cfg->mcp_enabled = false;
	cfg->system_prompt = ctx->jobs->rpc ? fyai_agent_system_prompt :
		fyai_agent_user_system_prompt;
	if (fy_is_mapping(r->persona)) {
		rc = fyai_agent_persona_apply(ctx, r->persona, r->fork_mode);
		fyai_error_check(ctx, !rc, err,
				 "could not apply the sub-agent persona");
	}
	rc = agent_result_setup(ctx, r);
	fyai_error_check(ctx, !rc, err,
			 "could not apply the result schema of the persona");
	rc = fyai_config_grammar_gate(cfg);
	fyai_error_check(ctx, !rc, err,
			 "could not apply sub-agent endpoint capabilities");
	if (fy_get(r->args, "_fyai_btw", false))
		/*
		 * A side question has no UI of its own; it renders for the
		 * terminal's ground, not the fullscreen theme ground. The
		 * child opens no UI, so primary only says that.
		 */
		cfg->screen = "primary";

	if (!ctx->jobs->rpc && ctx->link->curl) {
		curl_easy_cleanup(ctx->link->curl);
		ctx->link->curl = NULL;
	}
	rc = fyai_curl_easy_reinit(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not initialize the sub-agent request");

	rc = fyai_request_state_apply(ctx);
	fyai_error_check(ctx, !rc, err,
			 "could not apply sub-agent request settings");

	/* Add a persona to a fork as a user instruction. */
	if (r->fork_mode && !r->revive) {
		ctx->turn->last_message = fyai_turn_append(ctx, ctx->turn->last_message,
			fy_sequence(fyai_make_instruction_message(ctx,
					cfg->system_prompt)));
		ctx->turn->last_message = fyai_output_record(ctx, ctx->turn->last_message,
			FYAI_OUTPUT_USER, cfg->system_prompt);
	}
	if (!r->fork_mode && !r->revive) {
		ctx->turn->last_message = fyai_turn_append(ctx, ctx->turn->last_message,
			fy_sequence(fyai_make_system_message(ctx,
					cfg->system_prompt)));
		ctx->turn->last_message = fyai_output_record(ctx, ctx->turn->last_message,
			FYAI_OUTPUT_SYSTEM, cfg->system_prompt);
	}
	task_v = fy_get(r->args, "task", fy_invalid);
	/* A skill run as a sub-agent is loaded here, in its own process. */
	skill_name = fy_get(r->skill_v, "name", fy_invalid);
	if (fy_is_string(skill_name)) {
		skill_args = fy_get(r->skill_v, "args", fy_invalid);
		task_v = fyai_skill_task(ctx, ctx->transient->gb,
					 fy_castp(&skill_name, ""),
					 fy_castp(&skill_args, ""));
		fyai_error_check(ctx, fy_is_string(task_v), err,
				 "could not load the skill '%s'",
				 fy_castp(&skill_name, ""));
	}
	task = fy_castp(&task_v, "");
	ctx->turn->last_message = fyai_turn_append(ctx, ctx->turn->last_message,
		fy_sequence(fyai_make_instruction_message(ctx, task)));
	fyai_uitranscript_task(ctx, task);
	ctx->turn->last_message = fyai_output_record(ctx, ctx->turn->last_message,
		FYAI_OUTPUT_USER, task);
	fyai_prof_stamp(&t_intern);
	ctx->turn->last_message = fy_gb_internalize(ctx->arena->gb, ctx->turn->last_message);
	fyai_prof_since("agent_input_internalize", &t_intern);
	fyai_error_check(ctx, fy_is_valid(ctx->turn->last_message), err,
			 "could not store the sub-agent input");
	return 0;
err:
	return -1;
}

/* Run the turns of the sub-agent and take its final report. */
static int agent_run_turn(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_event_input input = {};
	int nudges = 0;

	/* Render only when the parent supplied a terminal. */
	ctx->tty->stdout_tty = cfg->agent_pty;

	if (ctx->jobs->rpc && ctx->turn->relay_gate) {
		ctx->turn->gate = &agent_gate_ops;
		ctx->turn->gate_data = NULL;
	}
	if (ctx->jobs->rpc && ctx->turn->relay_steps) {
		ctx->turn->observe = agent_step_relay;
		ctx->turn->observe_data = NULL;
	}

	/* Open a promptless display on the supplied terminal. */
	if (cfg->agent_pty && !fyai_ui_open(ctx))
		fyai_ui_prompt_enabled(ctx, false);

	/* Restore background work left by a previous dead process. */
	if (r->revive && fyai_pending_restore(ctx))
		fyai_warning(ctx, "durable: the pending work was not restored");

	r->turn = fyai_run_turn(ctx, ctx->turn->last_message);
	while (fy_is_valid(r->turn) && !fyai_loop_terminating(ctx->loop) &&
	       fyai_event_queued(ctx->waitq)) {
		/*
		 * A wait whose owner settled since the poll is dropped.
		 * The queue may then be empty, so the loop re-checks.
		 */
		if (!fyai_inbox_take(ctx, &input))
			break;

		ctx->turn->last_message = r->turn;
		ctx->turn->last_message = fyai_turn_append_event(ctx, r->turn, &input);
		fyai_event_input_clear(&input);
		r->turn = fyai_run_turn(ctx, ctx->turn->last_message);
	}
	r->turn = fyai_report_diag(ctx, r->turn);
	/* Identify the failed sub-agent after its own cause. */
	fyai_error_check(ctx, fy_is_valid(r->turn), err,
			 "sub-agent '%s' did not complete its turn (model %s, "
			 "%s)", fy_castp(&r->name, ""),
			 cfg->model ? cfg->model : "unset",
			 fyai_api_to_string(cfg->api_mode));
	ctx->turn->last_message = r->turn;
	/*
	 * A persona with a result schema returns the result. One that ended
	 * in text is asked for it again, a few times.
	 */
	while (fy_is_mapping(ctx->turn->output_schema) &&
	       !fy_is_valid(ctx->turn->structured_output) &&
	       nudges++ < AGENT_RESULT_NUDGES &&
	       !fyai_loop_terminating(ctx->loop)) {
		ctx->turn->last_message = fyai_turn_append(ctx, r->turn,
			fy_sequence(fyai_make_instruction_message(ctx,
				"Give the result now: call structured_output "
				"with it.")));
		r->turn = fyai_report_diag(ctx,
				fyai_run_turn(ctx, ctx->turn->last_message));
		fyai_error_check(ctx, fy_is_valid(r->turn), err,
				 "sub-agent '%s' did not give its result",
				 fy_castp(&r->name, ""));
		ctx->turn->last_message = r->turn;
	}
	if (fy_is_mapping(ctx->turn->output_schema)) {
		fyai_error_check(ctx, fy_is_valid(ctx->turn->structured_output),
				 err, "sub-agent '%s' ended without its result",
				 fy_castp(&r->name, ""));
		r->report = fy_gb_internalize(ctx->transient->gb, fy_value(
			fyut_emit_json_string(ctx->transient->gb,
					      ctx->turn->structured_output)));
		return 0;
	}
	r->report = fyai_agent_final_text(ctx, r->turn);
	return 0;
err:
	return -1;
}

/* Publish the durable conversation of the sub-agent. */
static int agent_run_publish(struct fyai_ctx *ctx, struct agent_run *r)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic persona_model;
	const char *model_bare;
	int rc;

	/* Publish the durable sub-agent conversation. */
	if (ctx->bstate->agent_branch) {
		/* Preserve the original agent metadata when reviving it. */
		if (!r->revive)
			ctx->bstate->agent = fy_gb_mapping(ctx->arena->gb,
				"name", fyai_generic_or_null(r->name),
				"description", fyai_generic_or_null(r->description),
				"context", r->fork_mode ? "fork" : "fresh",
				"persona", fyai_generic_or_null(r->persona_v));
		/*
		 * Store the resolved provider and model on the branch. A revive
		 * without a persona resolves the same offering from them. The
		 * persona path can keep the provider prefix on the wire model.
		 * Store the bare model to prevent a doubled prefix. A fork keeps
		 * the parent model, and an agent with no persona keeps the parent
		 * configuration. Neither stores a model key.
		 */
		persona_model = fy_get(r->persona, "model", fy_invalid);
		if (!r->fork_mode && fy_is_string(persona_model) &&
		    !fy_str_empty(cfg->model) && !fy_str_empty(cfg->provider) &&
		    fy_is_valid(fyai_catalog_provider(
			    fyai_catalog_effective(cfg->catalog, cfg->gb),
			    cfg->provider))) {
			model_bare = strchr(cfg->model, '/');
			model_bare = model_bare ? model_bare + 1 : cfg->model;
			ctx->bstate->config = fy_set_at_pathstr(ctx->arena->gb,
				ctx->bstate->config, "model",
				fy_stringf(ctx->arena->gb, "%s/%s", cfg->provider,
					   model_bare));
			fyai_error_check(ctx, fy_is_valid(ctx->bstate->config), err,
					 "could not persist the sub-agent model");
		}
		fyai_branch_op_set(ctx, r->revive ? FYAI_BRANCH_OP_TURN :
					 FYAI_BRANCH_OP_CREATE, NULL);
		rc = fyai_publish_state(ctx);
		fyai_error_check(ctx, !rc, err,
			"could not publish the sub-agent conversation on '%s'",
			ctx->bstate->agent_branch);
	}
	/*
	 * The turn and its final report say whether the sub-agent completed.
	 * A tool call it recovered from raises a diagnostic of its own, and
	 * the run that recovered is not a failed one.
	 */
	fyai_error_check(ctx,
			 fy_is_string(r->report) &&
			 *fy_castp(&r->report, ""),
			 err, "the sub-agent returned no final report");
	return 0;
err:
	return -1;
}

fy_generic fyai_agent_run(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	struct agent_run r = { .args = args };

	*okp = false;
	if (agent_run_branch(ctx, &r) || agent_run_persona(ctx, &r) ||
	    agent_run_setup(ctx, &r) || agent_run_turn(ctx, &r) ||
	    agent_run_publish(ctx, &r))
		goto err;
	*okp = true;
	fyai_ui_close(ctx);
	return r.report;

err:
	fyai_ui_close(ctx);
	return fy_invalid;
}

/*
 * A background sub-agent runs in a job group of its own, because the group of
 * the turn that started it is cancelled when that turn ends. The run owns the
 * group until the sub-agent ends, then retains its name for event lookup.
 */
struct fyai_agent_bg_run {
	struct fyai_agent_bg_run *next;
	struct fyai_ctx *ctx;
	struct fyai_tool_job_group *group;	/* NULL once it has finished */
	const char *name;
	char *call;		/* serialized tool-call JSON for restart */
	char handle[FYAI_BRANCH_COMPONENT_MAX + 1];
	struct fyai_scope_pin pin;	/* it holds the scope of its exchange */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_agent_bg_run_ctx(const struct fyai_agent_bg_run *o)
{
	return o->ctx;
}

bool fyai_agent_background_requested(fy_generic args)
{
	return fy_get(args, "background", false);
}

static void agent_bg_free(struct fyai_agent_bg_run *run)
{
	fyai_tool_job_group_destroy(run->group);
	fyai_scope_unpin(fyai_agent_bg_run_ctx(run)->scope, &run->pin);
	free(run->call);
	free(run);
}

/* Queue the end of the sub-agent for the model; it is not shown to the user. */
static void agent_bg_finish(void *userdata)
{
	struct fyai_agent_bg_run *run = userdata;
	struct fyai_ctx *ctx = fyai_agent_bg_run_ctx(run);
	fy_generic result = fy_invalid;
	const char *report;
	struct fy_generic_builder *gb;
	bool ok = false;
	int rc;

	gb = fyai_ctx_transient_gb(ctx);
	fyai_error_check(ctx, gb, release,
			 "agent: could not collect the report of '%s'",
			 run->name);
	rc = fyai_tool_job_group_collect(run->group, 0, &result, &ok);
	report = fy_is_string(result) ? fy_castp(&result, "") : "";
	fyai_subagents_source_lifecycle(ctx, run->name,
					rc || !ok ? FYAI_SUBAGENT_FAILED :
						    FYAI_SUBAGENT_FINISHED,
					report);
release:
	fyai_tool_job_group_destroy(run->group);
	run->group = NULL;
}

static void agent_bg_complete(struct fyai_tool_job_group *group, void *userdata)
{
	struct fyai_agent_bg_run *run = userdata;

	(void)group;
	(void)fyai_event_defer(fyai_ctx_loop(fyai_agent_bg_run_ctx(run)), agent_bg_finish, run);
}

fy_generic fyai_agent_background(struct fyai_ctx *ctx, fy_generic args,
				 bool *okp)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	struct fyai_agent_bg_run *run = NULL;
	fy_generic call, gname, result = fy_invalid;
	const char *json, *name;
	bool ok = false;
	int rc;

	*okp = false;
	gname = fy_get(args, "name", fy_invalid);
	name = fy_is_string(gname) ? fy_castp(&gname, "agent") : "agent";
	/* The group runs the call as a foreground one, retained past the turn. */
	args = fy_assoc(gb, fy_disassoc(gb, args, "background"),
			"_fyai_background", true);
	json = fyut_emit_json_string(gb, args);
	fyai_error_check(ctx, json, err,
			 "agent: could not encode the background call");
	call = fy_mapping(gb, "type", "function_call",
			  "name", "agent", "arguments", json);
	run = calloc(1, sizeof(*run));
	fyai_error_check(ctx, run, err,
			 "agent: could not allocate the background run");
	run->ctx = ctx;
	run->call = strdup(json);
	fyai_error_check(ctx, run->call, err,
			 "agent: could not keep the background call");
	run->name = fyai_ctx_keep_str(ctx, name);
	fyai_branch_sanitize(name, "agent", run->handle, sizeof(run->handle));
	fyai_error_check(ctx, run->name, err,
			 "agent: could not retain the agent name");
	run->group = fyai_tool_job_group_create_notify(ctx,
			agent_bg_complete, run);
	fyai_error_check(ctx, run->group, err,
			 "agent: could not create the background group");
	rc = fyai_tool_job_group_add(run->group, call);
	fyai_error_check(ctx, !rc, err,
			 "agent: could not add the background call");
	rc = fyai_tool_job_group_submit(run->group);
	fyai_error_check(ctx, !rc, err,
			 "agent: could not start the background call");
	if (fyai_tool_job_group_done(run->group)) {
		/* A job that ends at once did not start: this is its cause. */
		fyai_event_defer_cancel(fyai_ctx_loop(ctx), agent_bg_finish, run);
		(void)fyai_tool_job_group_collect(run->group, 0, &result, &ok);
		if (fy_is_string(result))
			result = fy_gb_internalize(gb, result);
		agent_bg_free(run);
		return fy_is_string(result) ? result :
			fy_value(gb, "tool error: the sub-agent did not start");
	}
	run->next = ctx->jobs->agent_bg;
	ctx->jobs->agent_bg = run;
	/* Its tools join the scope for as long as it runs. */
	fyai_scope_pin(ctx->scope, &run->pin);
	*okp = true;
	return fy_stringf(gb, "[agent '%s' started in the background]\n"
			  "It does not hold your turn. Keep working; its "
			  "report is given to you in a new turn when it ends.",
			  name);

err:
	if (run)
		agent_bg_free(run);
	return fy_value(gb, "tool error: the sub-agent could not start in the "
			"background");
}

bool fyai_agent_background_running(struct fyai_ctx *ctx, const char *name)
{
	struct fyai_agent_bg_run *run;

	for (run = ctx->jobs->agent_bg; run; run = run->next)
		if (run->group &&
		    (!strcmp(run->name, name) || !strcmp(run->handle, name)))
			return true;
	return false;
}

const char *fyai_agent_background_original_name(struct fyai_ctx *ctx,
						 const char *name)
{
	struct fyai_agent_bg_run *run;

	for (run = ctx->jobs->agent_bg; run; run = run->next)
		if (!strcmp(run->name, name) || !strcmp(run->handle, name))
			return run->name;
	return NULL;
}

fy_generic fyai_agents_pending(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	const struct fyai_agent_bg_run *run;
	fy_generic rows = fy_sequence(gb), row;

	for (run = ctx->jobs->agent_bg; run; run = run->next) {
		if (!run->group || !run->call)
			continue;
		row = fy_mapping(gb, "kind", "agent", "name", run->name,
				 "call", fy_value(gb, run->call));
		rows = fy_append(gb, rows, row);
	}
	return rows;
}

int fyai_agent_restore(struct fyai_ctx *ctx, fy_generic record)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic_sized_string text;
	fy_generic call, task, name, result;
	bool ok = false;

	call = fy_get(record, "call", fy_invalid);
	name = fy_get(record, "name", fy_invalid);
	fyai_error_check(ctx, fy_is_string(call) && fy_is_string(name), err,
			 "agent: a stored record has no name or call");
	text.data = fy_castp(&call, "");
	text.size = strlen(text.data);
	call = fy_parse(gb, text, FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING,
			NULL);
	task = fy_get(call, "task", fy_invalid);
	fyai_error_check(ctx, fy_is_mapping(call) && fy_is_string(task), err,
			 "agent: the stored call of '%s' has no task",
			 fy_castp(&name, ""));
	/* Resume from the sub-agent's persisted branch history. */
	call = fy_assoc(gb, call, "task",
			fy_stringf(gb, "The session was lost and you start again. "
				   "Go on from the last step of your conversation, "
				   "if it has one. A message that was sent to you or "
				   "by you before can be lost: send it again if it "
				   "matters.\n\n%s", fy_castp(&task, "")));
	result = fyai_agent_background(ctx, call, &ok);
	fyai_error_check(ctx, ok, err, "agent: could not restart '%s': %s",
			 fy_castp(&name, ""),
			 fy_is_string(result) ? fy_castp(&result, "") : "failed");
	fyai_subagents_source_lifecycle(ctx, fy_castp(&name, ""),
					FYAI_SUBAGENT_RESTARTED, NULL);
	return 0;
err:
	return -1;
}

void fyai_agent_background_close(struct fyai_ctx *ctx)
{
	struct fyai_agent_bg_run *run, *next;

	for (run = ctx->jobs->agent_bg; run; run = next) {
		next = run->next;
		fyai_event_defer_cancel(fyai_ctx_loop(ctx), agent_bg_finish, run);
		agent_bg_free(run);
	}
	ctx->jobs->agent_bg = NULL;
	fyai_subagents_source_release(ctx);
}

/* The loop sources of the parent are not the child's to remove. */
void fyai_agent_background_abandon(struct fyai_ctx *ctx)
{
	ctx->jobs->agent_bg = NULL;
	memset(&ctx->jobs->subagents_src, 0, sizeof(ctx->jobs->subagents_src));
}

/* The `agent` tool: delegate the call, or start it in the background. */
static fy_generic tool_agent(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	fy_generic result_generic;
	fy_generic agent_name;
	const char *who;
	char *diag;

	if (fyai_agent_background_requested(args))
		return fyai_agent_background(ctx, args, okp);

	/* Copy the name to this frame before fyai_agent_run() reopens the arena. */
	agent_name = fy_get(args, "name");
	who = fy_is_string(agent_name) ?
		fy_sprintfa("%s", fy_castp(&agent_name, "")) : NULL;
	result_generic = fyai_agent_run(ctx, args, okp);
	if (fy_is_valid(result_generic))
		return result_generic;
	/* A failed arena reopen leaves no transient builder. */
	if (!ctx->transient->gb && fyai_setup_transient_builder(ctx))
		return fy_invalid;
	/* Quote the cause without consuming the user's diagnostic. */
	diag = fyai_diag_string(fyai_ctx_diag(ctx));
	result_generic = fy_stringf(ctx->transient->gb,
		"tool error: sub-agent%s%s%s failed: %s",
		who && *who ? " '" : "", who ? who : "",
		who && *who ? "'" : "",
		diag && *diag ? diag : "no reason was recorded");
	free(diag);
	return result_generic;
}

static void tool_head_agent(struct fyai_ctx *ctx, FILE *mf,
			    struct fy_generic_builder *gb, fy_generic args,
			    int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic gname, gdesc;
	const char *name, *desc;

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	gname = fy_get(args, "name");
	gdesc = fy_get(args, "description");
	name = fy_castp(&gname, "");
	desc = fy_castp(&gdesc, "");
	if (*name)
		fprintf(mf, "**agent** [%s] %s\n\n", name,
			*desc ? desc : "delegated task");
	else
		fprintf(mf, "**agent** %s\n\n",
			*desc ? desc : "delegated task");
}

static fy_generic tool_agent_message(struct fyai_ctx *ctx, fy_generic args,
				     bool *okp)
{
	fy_generic name = fy_get(args, "name", fy_invalid);
	fy_generic message = fy_get(args, "message", fy_invalid);
	fy_generic receipt = fy_get(args, "receipt", fy_invalid);
	fy_generic reply = fy_get(args, "reply_to", fy_invalid);
	const char *who = fy_castp(&name, "");
	const char *body = fy_castp(&message, "");
	const char *label = fy_castp(&receipt, "");
	const char *reply_to = fy_castp(&reply, "");

	*okp = !fyai_agents_message(ctx, who, body, label, reply_to);
	if (!*okp)
		return fy_value(ctx->transient->gb,
				"tool error: agent is not running or the message could not be sent");
	return fy_stringf(ctx->transient->gb,
			  "message sent; wait for '%s' to learn whether it was queued",
			  label);
}

static void tool_head_agent_message(struct fyai_ctx *ctx, FILE *mf,
		struct fy_generic_builder *gb, fy_generic args,
		int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic name = fy_get(args, "name", fy_invalid);

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**agent message** [%s]\n\n", fy_castp(&name, ""));
}

static fy_generic tool_ask_parent(struct fyai_ctx *ctx, fy_generic args,
				  bool *okp)
{
	const char *name = fy_get(args, "name", "");
	const char *question = fy_get(args, "question", "");

	*okp = !fyai_agents_ask_parent(ctx, name, question);
	if (!*okp)
		return fy_value(ctx->transient->gb,
				"tool error: ask_parent needs a live parent and a unique question name");
	return fy_stringf(ctx->transient->gb,
			  "question sent; wait for '%s' to receive the parent's answer",
			  name);
}

static void tool_head_ask_parent(struct fyai_ctx *ctx, FILE *mf,
		struct fy_generic_builder *gb, fy_generic args,
		int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**ask parent** [%s]\n\n", fy_get(args, "name", ""));
}

const struct fyai_tool_def fyai_agent_defs[] = {
	{ .name = "agent", .run = tool_agent, .head = tool_head_agent,
	  .in_parent = fyai_agent_background_requested,
	  .flags = FYAI_TOOL_MARKED | FYAI_TOOL_NOT_FOR_CHILD |
		   FYAI_TOOL_INSTANT,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "agent_message", .run = tool_agent_message,
	  .head = tool_head_agent_message,
	  .flags = FYAI_TOOL_PARENT,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "ask_parent", .run = tool_ask_parent,
	  .head = tool_head_ask_parent,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_CHILD_ONLY,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
};
const size_t fyai_agent_defs_count = ARRAY_SIZE(fyai_agent_defs);

static int fyai_agent_rpc_verb(struct fyai_ctx *ctx);

int fyai_agent_verb(struct fyai_ctx *ctx)
{
	fy_generic report;
	const char *task;
	bool ok = false;

	if (ctx->cfg->tool_exec)
		return fyai_tool_child_exec_serve(ctx);
	if (ctx->cfg->agent_rpc)
		return fyai_agent_rpc_verb(ctx);

	task = ctx->cfg->prompt ? ctx->cfg->prompt : "";
	report = fyai_agent_run(ctx,
			fy_mapping(fyai_ctx_transient_gb(ctx),
				   "task", task),
			&ok);
	if (!ok || fy_is_invalid(report)) {
		fyai_error(ctx, "agent: the sub-agent did not complete");
		return -1;
	}
	fyai_result(ctx, "%s\n", fy_castp(&report, ""));
	return 0;
}

struct agent_rpc {
	struct fyai_ctx *ctx;
	struct fyrpc_conn *conn;
	fy_generic run_id;
	const char *task;
	const char *name;
	const char *description;
	bool run_pending;
	bool ran;
	bool quit;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *agent_rpc_ctx(const struct agent_rpc *o)
{
	return o->ctx;
}

static fy_generic agent_rpc_error(struct fyai_ctx *ctx, long long code,
				  const char *message)
{
	return fy_mapping(fyai_ctx_transient_gb(ctx),
			  "code", code, "message", message);
}

/* Build an agent/run error that includes the collected cause. */
static fy_generic agent_rpc_failure(struct fyai_ctx *ctx)
{
	fy_generic error;
	char *why;

	why = fyai_diag_string(fyai_ctx_diag(ctx));
	error = fy_gb_mapping(fyai_ctx_transient_gb(ctx),
			      "code", -32000LL,
			      "message", "the sub-agent did not complete",
			      "data", !fy_str_empty(why) ? fy_value(why) :
				      fy_null);
	free(why);
	return error;
}

static fy_generic agent_rpc_serve(struct fyrpc_conn *conn, const char *method,
				  fy_generic params, fy_generic id,
				  void *userdata, fy_generic *errorp)
{
	struct agent_rpc *rpc = userdata;
	struct fyai_ctx *ctx = agent_rpc_ctx(rpc);
	const char *task;

	if (!strcmp(method, "initialize")) {
		return fy_mapping(fyai_ctx_transient_gb(ctx),
				  "agentId", fy_get(params, "name", "agent"),
				  "protocol", 1LL);
	}
	if (!strcmp(method, "shutdown")) {
		rpc->quit = true;
		return fy_null;
	}
	if (!strcmp(method, "agent/focus")) {
		/* The parent says whether the user is at this agent. */
		ctx->cfg->agent_focused = fy_get(params, "focused", false);
		/* The input pane shows only while the user is at the agent. */
		fyai_ui_prompt_enabled(ctx, ctx->cfg->agent_focused);
		fyai_ui_wake(ctx);
		return fy_invalid;
	}
	if (!strcmp(method, "agent/run")) {
		if (!fy_is_valid(id)) {
			return fy_invalid;
		}
		if (rpc->ran || rpc->run_pending) {
			*errorp = agent_rpc_error(ctx, -32003,
						  "agent is already running");
			return fy_invalid;
		}
		task = fy_get(params, "task", "");
		if (!task || !*task) {
			*errorp = agent_rpc_error(ctx, -32602,
						  "task is required");
			return fy_invalid;
		}
		rpc->task = task;
		rpc->name = fy_get(params, "name", "agent");
		rpc->description = fy_get(params, "description", "");
		rpc->run_id = id;
		rpc->run_pending = true;
		fyrpc_conn_defer(conn);
		return fy_invalid;
	}

	*errorp = agent_rpc_error(ctx, -32601, "method not found");
	return fy_invalid;
}

static int fyai_agent_rpc_verb(struct fyai_ctx *ctx)
{
	struct agent_rpc rpc;
	struct fyai_event_loop *el;
	struct fyrpc_conn *conn;
	fy_generic report;
	bool ok;
	int rc = -1;

	memset(&rpc, 0, sizeof(rpc));
	rpc.ctx = ctx;

	el = fyai_ctx_loop(ctx);
	fyai_error_check(ctx, el, out,
			 "agent: could not acquire the application event loop");

	conn = fyrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), STDOUT_FILENO, STDIN_FILENO,
				0, "agent", NULL);
	fyai_error_check(ctx, conn, out,
			 "agent: could not open the control channel");
	rc = fyrpc_conn_serve(conn, agent_rpc_serve, &rpc);
	fyai_error_check(ctx, !rc, out_conn,
			 "agent: could not serve the control channel");
	rpc.conn = conn;

	while (!rpc.quit) {
		if (rpc.run_pending) {
			rpc.run_pending = false;
			rpc.ran = true;
			report = fyai_agent_run(ctx,
					fy_mapping(fyai_ctx_transient_gb(ctx),
						   "task", rpc.task,
						   "name", rpc.name ?
							rpc.name : "agent",
						   "description",
						   rpc.description ?
							rpc.description : ""),
					&ok);
			if (ok && fy_is_valid(report))
				fyrpc_conn_respond(conn, rpc.run_id,
					fy_mapping(fyai_ctx_transient_gb(ctx),
						   "report", report),
					fy_invalid);
			else
				fyrpc_conn_respond(conn, rpc.run_id,
					fy_invalid,
					agent_rpc_failure(ctx));
			continue;
		}
		if (fyai_event_loop_step(el, -1) < 0)
			break;
	}

	while (fyrpc_conn_has_output(conn))
		if (fyai_event_loop_step(el, 1000) <= 0)
			break;
	rc = 0;

out_conn:
	fyrpc_conn_destroy(conn);
out:
	return rc;
}
