/*
 * fyai_cmd_misc.c - handlers of the smaller commands
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * The backends present what they read; a handler sets the arguments that
 * the backend takes from the configuration and calls it.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>

#include "fyai.h"
#include "fyai_history.h"
#include "fyai_mdimage.h"
#include "fyai_transport_boot.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_agents.h"
#include "fyai_asks.h"
#include "fyai_branch.h"
#include "fyai_config.h"
#include "fyai_decider.h"
#include "fyai_display.h"
#include "fyai_session.h"
#include "fyai_tools.h"
#include "fyai_ui.h"
#include "fyai_auth.h"
#include "fyai_catalog.h"
#include "fyai_log.h"
#include "fyai_monitor.h"
#include "fyai_wait.h"
#include "fyai_merge.h"
#include "fyai_builtin.h"
#include "fyai_mock.h"
#include "fyai_ptydrv.h"
#include "fyai_secret.h"
#include "fyai_storage.h"
#include "fyai_view.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

int fyai_cmd_reset(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *ref = fyai_cmd_arg_str(call, "ref");
	const char *branch;
	fy_generic project;
	long long turns;
	int rc;

	if (call->surface == FYAI_CMD_SESSION)
		fyai_error_check(ctx, !fyai_ui_busy(ctx) &&
				 !fyai_tools_active(ctx) &&
				 !fyai_agents_attached(ctx), err,
				 "branch changes require idle model and tool "
				 "work");
	/* The files first: a project that cannot take the state leaves the head where it is. */
	rc = fyai_project_state_restore(ctx, ref, fyai_cmd_arg_bool(call, "force"), call->gb,
					&project);
	fyai_error_check(ctx, !rc, err, "reset: could not restore the project state");
	rc = fyai_branch_reset(ctx, ref);
	fyai_error_check(ctx, !rc, err, "reset: could not move the branch "
			 "head");
	if (call->surface == FYAI_CMD_SESSION) {
		fyai_session_banner_update(ctx);
		fyai_ui_repaint(ctx);
	}
	branch = fyai_ctx_branch(ctx);
	turns = fyai_branch_turn_count(ctx->turn->last_message,
				       FYAI_BRANCH_WALK_MAX);
	*result = fy_mapping(call->gb, "branch", branch, "ref", ref,
			     "turns", turns,
			     "previous", fy_sprintfa("%s@{1}", branch),
			     "project_note", fy_is_valid(project) ?
				     fy_stringf(call->gb, "; the project: %s",
						fy_castp(&project, "")) :
				     fy_value(call->gb, ""));
	if (fy_is_valid(project))
		*result = fy_assoc(call->gb, *result, "project", project);
	return 0;
err:
	return -1;
}

int fyai_cmd_clear(struct fyai_cmd_call *call, fy_generic *result)
{
	if (fyai_session_clear(fyai_cmd_call_ctx(call)))
		return -1;
	*result = fy_mapping(call->gb, "branch", fyai_ctx_branch(fyai_cmd_call_ctx(call)));
	return 0;
}

/*
 * The API grammar in use, after a switch to MODE when one is given. The
 * switch stores the grammar; a live session also needs a credential.
 */
int fyai_cmd_api(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_cfg *cfg = ctx->cfg;
	const char *mode = fyai_cmd_arg_str(call, "mode");
	enum fyai_api_mode before = cfg->api_mode;

	if (fyai_session_api(ctx, mode, call->surface == FYAI_CMD_SESSION))
		return -1;
	*result = fy_mapping(call->gb,
		"api", fyai_api_to_string(cfg->api_mode),
		"model", cfg->model ? cfg->model : "",
		"provider", cfg->provider ? cfg->provider : "?",
		"url", cfg->api_url ? cfg->api_url : "?",
		"max_tokens", (long long)cfg->max_tokens,
		"unchanged", mode && before == cfg->api_mode,
		"shown", !mode || before != cfg->api_mode);
	return 0;
}

int fyai_cmd_context(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fyai_session_context_data(fyai_cmd_call_ctx(call), call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "context: cannot build the report");
	return 0;
err:
	return -1;
}

/*
 * The table of stats has formats of its own, currency and percent, that the
 * table options do not express; it keeps its renderer. The machine formats
 * take the data.
 */
int fyai_cmd_stats(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_stats_args *args = &fyai_cmd_call_ctx(call)->cfg->cmd.args.stats;
	struct fyai_stats_args saved = *args;
	int rc;

	if (call->format != FYAI_CMD_OUT_MARKDOWN) {
		*result = fyai_stats_data(fyai_cmd_call_ctx(call), call->gb);
		fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
				 "stats: cannot build the report");
		return 0;
	}
	args->format = fyai_cmd_arg_bool(call, "raw") ? FYAIOF_RAW :
		       FYAIOF_MARKDOWN;
	rc = fyai_show_stats(fyai_cmd_call_ctx(call));
	*args = saved;
	return rc;
err:
	return -1;
}

static bool list_provider_active(struct fyai_cfg *cfg, const char *name)
{
	return cfg->provider && name && !strcmp(cfg->provider, name);
}

/* True when @canon names a model of the capability decisions. */
static bool list_decision_model(fy_generic cat, fy_generic canon)
{
	fy_generic entry;

	if (!fy_is_string(canon))
		return false;
	entry = fyai_catalog_model(cat, fy_castp(&canon, ""));
	return fy_is_mapping(entry) &&
	       fyai_catalog_model_has_cap(entry, "decisions");
}

/* The providers of the catalogue and the models each serves. */
static fy_generic list_providers(struct fyai_cmd_call *call)
{
	struct fyai_cfg *cfg = fyai_cmd_call_ctx(call)->cfg;
	struct fy_generic_builder *gb = call->gb;
	fy_generic p, o, rows, models, active_model, name, canon, cat;
	bool active;

	rows = fy_seq_empty;
	cat = fyai_catalog_effective(cfg->catalog, gb);
	fy_foreach(p, fy_get(cat, "providers", fy_invalid)) {
		name = fy_get(p, "name", fy_invalid);
		active = list_provider_active(cfg, fy_castp(&name, ""));
		models = fy_seq_empty;
		active_model = fy_null;
		fy_foreach(o, fy_get(p, "models", fy_invalid)) {
			canon = fy_get(o, "canonical_id", fy_invalid);
			/* A decision model cannot chat: `list decider-models` names it. */
			if (list_decision_model(cat, canon))
				continue;
			models = fy_append(gb, models, canon);
			if (active && cfg->model &&
			    (fy_equal(canon, cfg->model) ||
			     fy_equal(fy_get(o, "provider_model_id",
					     fy_invalid), cfg->model)))
				active_model = canon;
		}
		rows = fy_append(gb, rows, fy_mapping(gb,
			"name", name, "active", active, "models", models,
			"available", fyai_catalog_provider_available(
				fyai_cmd_call_ctx(call), fy_castp(&name, "")),
			"active_model", active_model));
	}
	return rows;
}

/* True when @model of @provider is the model of the session. */
static bool list_model_active(struct fyai_cfg *cfg, fy_generic provider,
			      fy_generic model)
{
	fy_generic name, o;

	if (!cfg->model)
		return false;
	if (fy_equal(model, cfg->model))
		return true;
	name = fy_get(provider, "name", fy_invalid);
	if (!list_provider_active(cfg, fy_castp(&name, "")))
		return false;
	fy_foreach(o, fy_get(provider, "models", fy_invalid))
		if (fy_equal(fy_get(o, "canonical_id", fy_invalid), model))
			return fy_equal(fy_get(o, "provider_model_id",
					       fy_invalid), cfg->model);
	return false;
}

/*
 * The models of the catalogue and the providers that serve each: the chat
 * models, or with @decisions the decision models, which cannot chat.
 */
static fy_generic list_models(struct fyai_cmd_call *call, bool full,
			      bool decisions)
{
	struct fyai_cfg *cfg = fyai_cmd_call_ctx(call)->cfg;
	struct fy_generic_builder *gb = call->gb;
	fy_generic cat, m, p, o, rows, names, name, ready, ready_names, provider;
	bool active;

	cat = fyai_catalog_effective(cfg->catalog, gb);
	ready = fy_map_empty;
	fy_foreach(p, fy_get(cat, "providers", fy_invalid)) {
		provider = fy_get(p, "name", fy_invalid);
		ready = fy_assoc(gb, ready, provider, fyai_catalog_provider_available(
			fyai_cmd_call_ctx(call), fy_castp(&provider, "")));
	}
	rows = fy_seq_empty;
	fy_foreach(m, fy_get(cat, "models", fy_invalid)) {
		if (fyai_catalog_model_has_cap(m, "decisions") != decisions)
			continue;
		name = fy_get(m, "name", fy_invalid);
		active = false;
		names = fy_seq_empty;
		ready_names = fy_seq_empty;
		fy_foreach(p, fy_get(cat, "providers", fy_invalid)) {
			fy_foreach(o, fy_get(p, "models", fy_invalid)) {
				if (!fy_equal(fy_get(o, "canonical_id",
						     fy_invalid), name))
					continue;
				provider = fy_get(p, "name", fy_invalid);
				names = fy_append(gb, names, provider);
				if (fy_get(ready, provider, false))
					ready_names = fy_append(gb, ready_names, provider);
				active |= list_model_active(cfg, p, name);
				break;
			}
		}
		rows = fy_append(gb, rows, fy_null_filtered_mapping(gb,
			"name", name,
			"active", active,
			"providers", names,
			"available_providers", ready_names,
			"context_window", fy_get(m, "context_window", 0LL),
			"max_output_tokens", fy_get(m, "max_output_tokens", 0LL),
			"open_source", fy_get(m, "open_source", false),
			"display_name", full ? fy_get(m, "display_name", fy_null) :
				fy_null,
			"modalities", full ? fy_get(m, "modalities", fy_seq_empty) :
				fy_null,
			"capabilities", full ? fy_get(m, "capabilities",
						      fy_seq_empty) : fy_null));
	}
	return rows;
}

/* Strong text for what the session uses, in the Markdown table only. */
static fy_generic list_strong(struct fy_generic_builder *gb, fy_generic v)
{
	const char *s = fy_sprintfa("**%s**", fy_str(v) ? : "");

	return fy_value(gb, s);
}

static fy_generic list_decorate(struct fyai_cmd_call *call, fy_generic rows,
				const char *what)
{
	struct fyai_cfg *cfg = fyai_cmd_call_ctx(call)->cfg;
	struct fy_generic_builder *gb = call->gb;
	fy_generic row, out, items, item, list;
	const char *key, *active_provider;

	active_provider = cfg->auth_mode == FYAI_AUTH_CHATGPT ? "chatgpt" :
			  cfg->provider;
	key = !strcmp(what, "providers") ? "models" : "providers";
	out = fy_seq_empty;
	fy_foreach(row, rows) {
		items = fy_seq_empty;
		fy_foreach(item, fy_get(row, key, fy_invalid)) {
			if (!strcmp(what, "providers") ?
			    fy_equal(item, fy_get(row, "active_model",
						  fy_invalid)) :
			    (active_provider && fy_equal(item,
							 active_provider)))
				item = list_strong(gb, item);
			items = fy_append(gb, items, item);
		}
		list = fy_assoc(gb, row, key, items);
		if (fy_get(row, "active", false))
			list = fy_assoc(gb, list, "name",
					list_strong(gb, fy_get(row, "name",
							       fy_invalid)));
		out = fy_append(gb, out, list);
	}
	return out;
}

static fy_generic list_renderopts(struct fy_generic_builder *gb,
				  const char *what, bool full)
{
	fy_generic api = fy_mapping(gb, "api", fy_mapping(gb, "name", "API"));

	if (!strcmp(what, "deciders"))
		return fy_mapping(gb, "empty", "no deciders",
			"keys", fy_sequence(gb, "name", "from", "model",
					    "options", "description"),
			"columns", fy_mapping(gb,
				"name", fy_mapping(gb, "name", "Decider",
						   "align", "left"),
				"from", fy_mapping(gb, "name", "From",
						   "align", "left"),
				"model", fy_mapping(gb, "name", "Model",
						    "align", "left"),
				"options", fy_mapping(gb, "name", "Options",
						      "align", "left"),
				"description", fy_mapping(gb, "name",
							  "Description",
							  "align", "left")));
	if (!strcmp(what, "turns"))
		return fy_mapping(gb, "empty", "no turns",
			"keys", fy_sequence(gb, "index", "role", "provider",
					    "api", "tokens"),
			"columns", api);
	if (!strcmp(what, "exchanges"))
		return fy_mapping(gb, "empty", "no exchanges",
			"keys", fy_sequence(gb, "index", "provider", "api",
					    "tokens"),
			"columns", api);
	if (!strcmp(what, "reflog"))
		return fy_mapping(gb, "empty", "no ref log",
			"keys", fy_sequence(gb, "index", "ref", "kind", "from",
					    "model", "created", "project"),
			"columns", fy_mapping(gb,
				"ref", fy_mapping(gb, "name", "Ref",
						  "align", "left"),
				"from", fy_mapping(gb, "name", "From",
						   "align", "left"),
				"created", fy_mapping(gb, "name", "When",
						      "align", "left",
						      "format", "time")));
	if (!strcmp(what, "models") || !strcmp(what, "decider-models"))
		return fy_mapping(gb, "empty", !strcmp(what, "models") ?
					"no models" : "no decision models",
			"keys", full ?
				fy_sequence(gb, "name", "display_name",
					    "providers", "available_providers",
					    "context_window",
					    "max_output_tokens", "open_source",
					    "modalities", "capabilities") :
				fy_sequence(gb, "name", "providers",
					    "available_providers", "context_window",
					    "max_output_tokens", "open_source"),
			"columns", fy_mapping(gb,
				"name", fy_mapping(gb, "name", "Model"),
				"context_window", fy_mapping(gb, "name",
							     "Context"),
				"max_output_tokens", fy_mapping(gb, "name",
								"Max Output"),
				"open_source", fy_mapping(gb, "name", "Open",
							  "align", "left"),
				"display_name", fy_mapping(gb, "name",
							   "Display")));
	if (!strcmp(what, "sessions") || !strcmp(what, "shells") ||
	    !strcmp(what, "agents") || !strcmp(what, "waits") ||
	    !strcmp(what, "monitors") || !strcmp(what, "daemons") ||
	    !strcmp(what, "questions") ||
	    !strcmp(what, "messages") || !strcmp(what, "sources"))
		return fy_mapping(gb, "empty", "none");
	return fy_mapping(gb, "empty", "no providers configured",
		"keys", fy_sequence(gb, "name", "available", "models"),
		"columns", fy_mapping(gb,
			"name", fy_mapping(gb, "name", "Provider")));
}

/* The rows of the live work of @what, or fy_invalid when @what is not live. */
static fy_generic list_live(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			    const char *what)
{
	fy_generic rows, row, kind;
	bool shells;

	if (!strcmp(what, "waits"))
		return fyai_waits_rows(ctx->waitq, gb);
	if (!strcmp(what, "monitors"))
		return fyai_monitors_rows(ctx, gb);
	if (!strcmp(what, "sources"))
		return fyai_mcp_sources_rows(ctx->mcp, gb);
	if (!strcmp(what, "daemons"))
		return fyai_scope_rows(ctx->scope, gb);
	if (!strcmp(what, "questions"))
		return fy_concat(gb, fyai_asks_rows(ctx->askq, gb),
				 fyai_agents_parent_ask_rows(ctx, gb));
	if (!strcmp(what, "messages"))
		return fyai_agents_message_rows(ctx, gb);
	if (!strcmp(what, "sessions"))
		return fyai_tools_sessions_data(ctx, gb);
	if (strcmp(what, "shells") && strcmp(what, "agents"))
		return fy_invalid;
	shells = !strcmp(what, "shells");
	rows = fy_sequence(gb);
	fy_foreach(row, fyai_tools_sessions_data(ctx, gb)) {
		kind = fy_get(row, "kind", fy_invalid);
		if (shells == fy_equal(kind, "shell"))
			rows = fy_append(gb, rows, row);
	}
	return rows;
}

/* Present @rows as the result of a list call; -1 with the cause raised. */
static int list_finish(struct fyai_cmd_call *call, fy_generic rows,
		       fy_generic *result)
{
	const char *what = fyai_cmd_arg_str(call, "what");
	bool full = fyai_cmd_arg_bool(call, "full");

	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(rows), err, "list: cannot "
			 "build the %s", what);
	call->renderopts = list_renderopts(call->gb, what, full);
	if (fyai_cmd_arg_bool(call, "raw"))
		call->renderopts = fy_assoc(call->gb, call->renderopts, "raw",
					    true);
	if (call->format == FYAI_CMD_OUT_MARKDOWN &&
	    (!strcmp(what, "models") || !strcmp(what, "providers")))
		rows = list_decorate(call, rows, what);
	*result = rows;
	return 0;
err:
	return -1;
}

static void list_models_complete(struct fyai_auth_models_request *request,
				 void *userdata)
{
	struct fyai_cmd_call *call = userdata;
	fy_generic rows, result = fy_invalid;
	int rc;

	if (!fyai_auth_models_done(request))
		return;
	rows = fyai_auth_models_collect(request, call->gb,
					fyai_cmd_arg_bool(call, "full"));
	rc = list_finish(call, rows, &result);
	fyai_cmd_done(call, rc ? -1 : 0, result);
}

static void list_models_cancel(struct fyai_cmd_call *call)
{
	fyai_auth_models_cancel(call->priv);
}

/* The request outlives its completion callback; release it with the call. */
static void list_models_cleanup(struct fyai_cmd_call *call)
{
	fyai_auth_models_destroy(call->priv);
	call->priv = NULL;
}

int fyai_cmd_list(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *what = fyai_cmd_arg_str(call, "what");
	bool full = fyai_cmd_arg_bool(call, "full");
	const char *why;
	struct fyai_auth_models_request *request;
	fy_generic rows, live;

	live = list_live(ctx, call->gb, what);
	if (!strcmp(what, "models") &&
	    ctx->cfg->auth_mode == FYAI_AUTH_CHATGPT &&
	    !ctx->transport->client && !ctx->cfg->no_auth &&
	    !fyai_auth_chatgpt_eligible(ctx->cfg, &why) &&
	    fyai_catalog_provider_available(ctx, "openai")) {
		request = fyai_auth_models_submit(ctx->cred, list_models_complete,
						  call);
		fyai_error_check(ctx, request, err, "list: cannot fetch the "
				 "models");
		call->priv = request;
		call->cleanup = list_models_cleanup;
		call->cancel = list_models_cancel;
		return FYAI_CMD_PENDING;
	}
	if (!strcmp(what, "models") || !strcmp(what, "decider-models"))
		rows = list_models(call, full, !strcmp(what, "decider-models"));
	else if (!strcmp(what, "deciders"))
		rows = fyai_deciders_rows(ctx->cfg, call->gb);
	else if (!strcmp(what, "turns"))
		rows = fyai_list_turns_data(ctx, call->gb);
	else if (!strcmp(what, "exchanges"))
		rows = fyai_list_exchanges_data(ctx, call->gb);
	else if (!strcmp(what, "reflog"))
		rows = fyai_list_reflog_data(ctx, call->gb);
	else if (fy_is_valid(live))
		rows = live;
	else
		rows = list_providers(call);
	return list_finish(call, rows, result);
err:
	return -1;
}

int fyai_cmd_diff(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_export_diff(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "from"),
				fyai_cmd_arg_str(call, "to"),
				fyai_cmd_arg_bool(call, "unified"));
}

int fyai_cmd_root(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_root_data(fyai_cmd_call_ctx(call), call->gb,
			      fyai_cmd_arg_str(call, "ref"),
			      fy_equal(fy_get(call->def, "command", fy_invalid),
				       "show"), result);
}

int fyai_cmd_join(struct fyai_cmd_call *call, fy_generic *result)
{
	bool rebase;

	(void)result;
	rebase = fy_equal(fy_get(call->def, "command", fy_invalid), "rebase");
	return fyai_branch_join(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "branch"),
				rebase ? FYAI_JOIN_REBASE : FYAI_JOIN_MERGE,
				fyai_cmd_arg_bool(call, "allow_unrelated"));
}

int fyai_cmd_gc(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_gc_args *args = &fyai_cmd_call_ctx(call)->cfg->cmd.args.gc;
	int rc;

	args->keep_reflogs = fy_get(call->args, "keep_reflogs", -1LL);
	if (fy_get(call->args, "tips", false))
		args->keep_reflogs = 1;
	args->grace = (unsigned int)fy_get(call->args, "grace", 3600LL);
	rc = fyai_gc_storage(fyai_cmd_call_ctx(call));
	if (rc < 0)
		return -1;
	*result = fy_mapping(call->gb, "arena", fyai_cmd_call_ctx(call)->cfg->arena_dir,
			     "compacted", (bool)(rc == 0), "missing", (bool)(rc == 1),
			     "project", fy_stringf(call->gb, "removed %zu manifests, %zu objects "
						   "and %zu view trees (%llu bytes)",
						   args->manifests, args->objects, args->runtimes,
						   args->bytes));
	return 0;
}

int fyai_cmd_export(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_export_view(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "file"),
				fyai_cmd_arg_str(call, "ref"));
}

/* A status line of the logs: on and off are words, not true and false. */
static fy_generic log_words(struct fy_generic_builder *gb, fy_generic data)
{
	fy_generic out, key, value;

	out = fy_map_empty;
	fy_foreach_key_value(key, value, data)
		out = fy_assoc(gb, out, key, fy_equal(value, true) ? "on" :
			       "off");
	return out;
}

/* The action is the subcommand; the target is the argument of the group. */
int fyai_cmd_log(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic action = fy_get(call->def, "command", fy_invalid);
	const char *target = fyai_cmd_arg_str(call, "target");
	fy_generic data;

	if (fy_equal(action, "view"))
		return fyai_log_view(ctx, target);
	if (fy_equal(action, "clear")) {
		if (fyai_log_clear_log(ctx, target))
			return -1;
		*result = fy_mapping(call->gb, "cleared", target);
		return 0;
	}
	if (fy_any_equal(action, "start", "stop"))
		fyai_log_set(ctx->cfg, target, fy_equal(action, "start"));
	/* The wire and the transport logs are written by the transport. */
	fyai_transport_sync_logging(ctx->transport);
	data = fyai_log_status_data(ctx, call->gb);
	*result = call->format == FYAI_CMD_OUT_MARKDOWN ?
		  log_words(call->gb, data) : data;
	return 0;
}

int fyai_cmd_secret(struct fyai_cmd_call *call, fy_generic *result)
{
	fy_generic cmd = fy_get(call->def, "command", fy_invalid);
	enum fyai_secret_command command;
	int rc;

	command = fy_equal(cmd, "set") ? FYAI_SECRET_SET :
		  fy_equal(cmd, "delete") ? FYAI_SECRET_DELETE :
		  FYAI_SECRET_STATUS;
	if (command == FYAI_SECRET_STATUS) {
		/* A backend that is not there is the answer, not a failure:
		 * the status says so. */
		*result = fyai_secret_status_data(fyai_cmd_call_ctx(call), call->gb,
						  fyai_cmd_arg_str(call,
								   "name"));
		fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
				 "secret: cannot build the status");
		return 0;
	}
	/* A value is read from the terminal, or from standard input with
	 * --stdin: never from the command line. */
	rc = fyai_secret_action(fyai_cmd_call_ctx(call), command,
			fyai_cmd_arg_str(call, "name"),
			fyai_cmd_arg_bool(call, "stdin"));
	if (!rc && call->surface == FYAI_CMD_SESSION)
		rc = fyai_session_refresh_credentials(fyai_cmd_call_ctx(call));
	return rc;
err:
	return -1;
}

int fyai_cmd_compact(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_session_compact(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "hint"));
}

/*
 * Present the rows of a search as a table of @keys, and name the words of
 * @query when no row holds them. A handler calls it after the search
 * succeeded.
 */
void fyai_cmd_found_table(struct fyai_cmd_call *call, fy_generic keys,
			  const char *query)
{
	struct fy_generic_builder *gb = call->gb;
	fy_generic empty;
	char *words;

	words = fyai_prompt_literal(query);
	if (!words)
		return;
	empty = fy_stringf(gb, "%s not found", words);
	free(words);
	call->renderopts = fy_mapping(gb, "empty", empty, "keys", keys);
}

int fyai_cmd_history_search(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_history_query q;
	struct fy_generic_builder *gb = call->gb;
	fy_generic keys, turn;
	const char *query = fyai_cmd_arg_str(call, "query");
	long long index;
	int rc;

	/* A turn that a search found: its messages, as Markdown. */
	index = fy_get(call->args, "turn", -1LL);
	if (index >= 0) {
		fyai_error_check(fyai_cmd_call_ctx(call), fy_str_empty(query),
				 err, "recall: give words to find, or --turn, "
				 "not both");
		rc = fyai_history_read(fyai_cmd_call_ctx(call), gb,
				       fyai_cmd_arg_str(call, "branch"), index,
				       &turn);
		if (rc)
			return rc;
		*result = fy_stringf(gb, "**%s** · turn %lld · %s\n\n%s",
				     fy_get(turn, "branch", ""), index,
				     fy_get(turn, "where", ""),
				     fy_get(turn, "text", ""));
		return 0;
	}
	fyai_error_check(fyai_cmd_call_ctx(call), !fy_str_empty(query), err,
			 "recall: give words to find, or --turn");
	q.query = query;
	q.scope = fyai_history_scope_parse(fyai_cmd_arg_str(call, "scope"));
	q.branches = fyai_history_branches_parse(
		fyai_cmd_arg_str(call, "branches"));
	q.role = fyai_history_role_parse(fyai_cmd_arg_str(call, "role"));
	q.limit = fy_get(call->args, "limit", 0LL);
	if (q.scope < 0 || q.branches < 0 || q.role < 0) {
		fyai_error(fyai_cmd_call_ctx(call),
			   "recall: unknown scope, branches or role");
		return -1;
	}
	rc = fyai_history_search(fyai_cmd_call_ctx(call), gb, &q, result);
	if (rc)
		return rc;
	keys = fy_sequence(gb, "branch", "turn", "where", "role", "text");
	fyai_cmd_found_table(call, keys, q.query);
	return 0;
err:
	return -1;
}

int fyai_cmd_title(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *title = NULL, *summary = NULL;
	int rc;

	rc = fyai_session_title(fyai_cmd_call_ctx(call), call->gb,
				fyai_cmd_arg_str(call, "text"),
				fyai_cmd_arg_bool(call, "summary"), &title,
				&summary);
	if (rc)
		return -1;
	*result = fy_mapping(call->gb, "title", title ? title : "",
			     "summary", summary ? summary : "");
	return 0;
}

/* Whether @file is an http: or https: URL. */
static bool render_is_url(const char *file)
{
	return !fy_str_empty(file) && (!strncmp(file, "http://", 7) ||
				       !strncmp(file, "https://", 8));
}

int fyai_cmd_render(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *file = fyai_cmd_arg_str(call, "file");
	char *md, *dir = NULL, *path = NULL, *url = NULL;
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct stat st;
	size_t len = 0;
	int rc;

	if (fyai_cmd_arg_bool(call, "network"))
		ctx->cfg->media_render_network = true;
	/* The converter opens a URL: read no bytes here. */
	if (render_is_url(file)) {
		fyai_error_check(ctx, ctx->cfg->media_render_network, err,
				 "render: a URL needs --network or media/render_network");
		rc = call->format == FYAI_CMD_OUT_MARKDOWN ?
		     fyai_mdimage_show(ctx, NULL, 0, file) : 0;
		fyai_error_check(ctx, rc > 0, err,
				 "render: cannot draw %s", file);
		*result = fy_invalid;
		return 0;
	}
	/* A directory is its index.html. */
	if (!fy_str_empty(file) && !stat(file, &st) && S_ISDIR(st.st_mode) &&
	    asprintf(&path, "%s/index.html", file) > 0)
		file = path;
	if (fy_str_empty(file) || !strcmp(file, "-"))
		md = read_stdin_bytes(&len);
	else {
		md = fyut_read_file_bytes(file, 0, 0, &len, NULL);
		if (!md)
			md = fyut_read_text_file(file);	/* a pipe, say */
	}
	fyai_error_check(fyai_cmd_call_ctx(call), md, err,
			 "render: cannot read %s", fy_str_empty(file) ||
			 !strcmp(file, "-") ? "standard input" : file);
	/* Draw an image as it is, as `kitten icat` does. */
	if (call->format == FYAI_CMD_OUT_MARKDOWN && !fy_str_empty(file) &&
	    strcmp(file, "-"))
		url = fyai_mdimage_file_url(file);
	rc = call->format == FYAI_CMD_OUT_MARKDOWN ?
	     fyai_mdimage_show(ctx, md, len, url) : 0;
	free(url);
	if (rc != 0) {
		free(md);
		free(path);
		*result = fy_invalid;
		return rc < 0 ? -1 : 0;
	}
	/* Draw the images of a document on a terminal that can. A relative
	 * target is relative to the file. */
	if (call->format == FYAI_CMD_OUT_MARKDOWN) {
		if (!fy_str_empty(file) && strrchr(file, '/'))
			dir = strndup(file, strrchr(file, '/') - file + 1);
		rc = fyai_mdimage_render(fyai_cmd_call_ctx(call), md, dir);
		free(dir);
	}
	*result = rc ? fy_invalid : fy_value(call->gb, (const char *)md);
	free(md);
	fyai_error_check(fyai_cmd_call_ctx(call), rc >= 0, err,
			 "render: cannot write the document");
	fyai_error_check(fyai_cmd_call_ctx(call), rc || fy_is_valid(*result),
			 err, "render: cannot keep the Markdown text");
	return 0;
err:
	return -1;
}

int fyai_cmd_mock_server(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *scenario = fyai_cmd_arg_str(call, "scenario");
	const char *rundir = fyai_cmd_arg_str(call, "rundir");

	*result = fy_invalid;
	return fyai_mock_serve(fyai_cmd_call_ctx(call), call->gb, scenario, rundir ? rundir : ".",
			       fyai_cmd_arg_bool(call, "log"));
}

/* A NULL-terminated vector of the strings of the array argument @name. */
static char **cmd_arg_vector(struct fyai_cmd_call *call, const char *name)
{
	fy_generic list = fy_get(call->args, name, fy_seq_empty), item;
	size_t n = fy_len(list), i;
	char **vec = calloc(n + 1, sizeof(*vec));

	if (!vec)
		return NULL;
	for (i = 0; i < n; i++) {
		item = fy_get_at(list, i);
		vec[i] = (char *)fy_gb_intern_string(call->gb,
						     fy_castp(&item, ""));
	}
	return vec;
}

int fyai_cmd_pty_driver(struct fyai_cmd_call *call, fy_generic *result)
{
	char **argv = cmd_arg_vector(call, "program");
	char **env = cmd_arg_vector(call, "env");
	int rc = -1;

	*result = fy_invalid;
	fyai_error_check(fyai_cmd_call_ctx(call), argv && env, out, "pty: out of memory");
	rc = fyai_ptydrv_run(fyai_cmd_call_ctx(call), call->gb,
			     fyai_cmd_arg_str(call, "script"),
			     fyai_cmd_arg_str(call, "output"), argv,
			     (char *const *)env, fyai_cmd_arg_str(call, "cast"));
out:
	free(argv);
	free(env);
	return rc;
}

int fyai_cmd_check_builtins(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fy_invalid;
	return fyai_builtin_check(fyai_cmd_call_ctx(call));
}
