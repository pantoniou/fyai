/*
 * fyai_cmd_catalog.c - handlers of the catalog command
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A handler returns what the catalogue holds for the caller to present, and
 * applies a change to a live session.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_catalog.h"
#include "fyai_config.h"

#define FYAI_MODULE FYAIEM_CATALOG

/* The model_info block and the model resolution follow the catalogue. */
static int catalog_changed(struct fyai_cmd_call *call, int rc)
{
	if (rc || call->surface != FYAI_CMD_SESSION)
		return rc;
	return fyai_config_rederive(fyai_cmd_call_ctx(call));
}

int fyai_cmd_catalog_show(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_catalog_document(fyai_cmd_call_ctx(call), result);
}

int fyai_cmd_catalog_list(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *what = fyai_cmd_arg_str(call, "what");

	*result = fyai_catalog_list_data(fyai_cmd_call_ctx(call), call->gb, what,
					 fyai_cmd_arg_bool(call, "available"));
	if (!fy_is_valid(*result))
		return -1;
	call->renderopts = !strcmp(what, "providers") ?
		fy_mapping(call->gb, "title", "Providers",
			   "keys", fy_sequence(call->gb, "name", "root_url",
					       "protocols", "available"),
			   "columns", fy_mapping(call->gb,
				"root_url", fy_mapping(call->gb, "name",
						       "Root URL"))) :
		fy_mapping(call->gb, "title", "Models",
			   "keys", fy_sequence(call->gb, "name",
					       "context_window",
					       "max_output_tokens",
					       "available_providers"));
	return 0;
}

/* The tools are prose: the result is their Markdown. */
int fyai_cmd_catalog_tools(struct fyai_cmd_call *call, fy_generic *result)
{
	char *md;

	md = fyai_catalog_tools_markdown(fyai_cmd_call_ctx(call),
					 fyai_cmd_arg_str(call, "agent"),
					 fyai_cmd_arg_bool(call, "full"));
	if (!md)
		return -1;
	*result = fy_value(call->gb, (const char *)md);
	free(md);
	return fy_is_valid(*result) ? 0 : -1;
}

int fyai_cmd_catalog_get(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_catalog_value(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "path"),
				  result);
}

int fyai_cmd_catalog_set(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return catalog_changed(call, fyai_catalog_set(fyai_cmd_call_ctx(call),
					fyai_cmd_arg_str(call, "path"),
					fyai_cmd_arg_str(call, "value")));
}

int fyai_cmd_catalog_delete(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return catalog_changed(call, fyai_catalog_delete(fyai_cmd_call_ctx(call),
					fyai_cmd_arg_str(call, "path")));
}

int fyai_cmd_catalog_import(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *file = fyai_cmd_arg_str(call, "file");
	fy_generic cat;

	if (catalog_changed(call, fyai_catalog_import(fyai_cmd_call_ctx(call), file)))
		return -1;
	cat = fyai_cmd_call_ctx(call)->bstate->catalog;
	*result = fy_mapping(call->gb, "file", file,
			     "models", (long long)fy_len(fy_get(cat, "models",
								fy_seq_empty)),
			     "providers", (long long)fy_len(fy_get(cat,
					"providers", fy_seq_empty)));
	return 0;
}

int fyai_cmd_catalog_export(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *file = fyai_cmd_arg_str(call, "file");

	/* Standard output takes the catalogue as a document. */
	if (!file) {
		*result = fyai_catalog_effective(fyai_cmd_call_ctx(call)->bstate->catalog,
						 fyai_cmd_call_ctx(call)->cfg->gb);
		return fy_is_valid(*result) ? 0 : -1;
	}
	return fyai_catalog_export(fyai_cmd_call_ctx(call), file);
}

int fyai_cmd_catalog_validate(struct fyai_cmd_call *call, fy_generic *result)
{
	if (fyai_catalog_validate(fyai_cmd_call_ctx(call)))
		return -1;
	*result = fy_mapping(call->gb, "valid", true);
	return 0;
}

int fyai_cmd_catalog_schema(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fyai_catalog_schema(call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "the catalogue schema does not load");
	return 0;
err:
	return -1;
}

int fyai_cmd_catalog_reset(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	if (catalog_changed(call, fyai_catalog_reset(fyai_cmd_call_ctx(call))))
		return -1;
	*result = fy_mapping(call->gb, "catalog", "embedded");
	return 0;
}

int fyai_cmd_catalog_sync(struct fyai_cmd_call *call, fy_generic *result)
{
	fy_generic summary;

	summary = fy_invalid;
	if (catalog_changed(call, fyai_catalog_sync(fyai_cmd_call_ctx(call),
						    call->gb, &summary)))
		return -1;
	*result = fy_mapping(call->gb, "summary", summary);
	return 0;
}

/* A session edits in a tile of the work pane and applies between turns. */
int fyai_cmd_catalog_edit(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	(void)result;
	if (call->surface == FYAI_CMD_CLI)
		return fyai_catalog_edit(ctx);
	fyai_error_check(ctx, !ctx->screen->config_edit, err,
			 "an editor is already active");
	ctx->screen->config_edit = fyai_catalog_edit_submit(ctx);
	return ctx->screen->config_edit ? 0 : -1;
err:
	return -1;
}

/*
 * The verb waits for the update program. A session runs it in a tile and
 * commits the output between turns.
 */
int fyai_cmd_catalog_update(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *providers[FYAI_CATALOG_UPDATE_PROVIDERS_MAX];
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	bool curated = fyai_cmd_arg_bool(call, "curated");
	fy_generic p;
	size_t n;

	(void)result;
	n = 0;
	/* A provider is named with --provider, or as a word. */
	fy_foreach(p, fy_concat(call->gb,
				fy_get(call->args, "provider", fy_seq_empty),
				fy_get(call->args, "names", fy_seq_empty))) {
		fyai_error_check(ctx, n < ARRAY_SIZE(providers), err,
				 "catalog: at most %zu providers in one update",
				 ARRAY_SIZE(providers));
		providers[n++] = fy_gb_intern_string(ctx->cfg->gb,
						     fy_castp(&p, ""));
	}
	if (call->surface == FYAI_CMD_CLI)
		return fyai_catalog_update(ctx, providers, n, curated);
	fyai_error_check(ctx, !ctx->screen->catalog_update, err,
			 "catalog: an update is already running");
	ctx->screen->catalog_update = fyai_catalog_update_submit(ctx, providers, n,
							 curated);
	return ctx->screen->catalog_update ? 0 : -1;
err:
	return -1;
}

/*
 * Determine the provider to refresh without full model resolution, which
 * would read credentials from the secret store that a public refresh does
 * not need. Prefer an explicit provider argument, then the active provider,
 * then the provider named by a provider/model prefix or a catalogue
 * offering.
 */
static const char *catalog_refresh_provider(struct fyai_cmd_call *call,
					    struct fyai_ctx *ctx,
					    const char *named)
{
	fy_generic cat, prov;
	const char *model, *slash;
	char *pfx;

	if (named)
		return named;
	if (!fy_str_empty(ctx->cfg->provider))
		return ctx->cfg->provider;
	model = ctx->cfg->model;
	if (fy_str_empty(model))
		return NULL;
	cat = fyai_catalog_effective(ctx->bstate->catalog, ctx->cfg->gb);
	slash = strchr(model, '/');
	if (slash) {
		pfx = strndup(model, (size_t)(slash - model));
		if (!pfx)
			return NULL;
		prov = fyai_catalog_provider(cat, pfx);
		free(pfx);
		if (fy_is_valid(prov))
			return fy_gb_intern_string(call->gb,
						   fy_get(prov, "name", ""));
	}
	prov = fyai_catalog_provider_for_model(cat, model, NULL);
	if (fy_is_valid(prov))
		return fy_gb_intern_string(call->gb,
					   fy_get(prov, "name", ""));
	return NULL;
}

static void catalog_refresh_complete(
		struct fyai_catalog_refresh_request *request, void *userdata)
{
	struct fyai_cmd_call *call = userdata;
	fy_generic result;
	int rc;

	if (!fyai_catalog_refresh_done(request))
		return;
	rc = fyai_catalog_refresh_collect(request, call->gb, &result);
	fyai_cmd_done(call, rc ? -1 : 0, rc ? fy_invalid : result);
}

static void catalog_refresh_cancel(struct fyai_cmd_call *call)
{
	fyai_catalog_refresh_cancel(call->priv);
}

static void catalog_refresh_cleanup(struct fyai_cmd_call *call)
{
	fyai_catalog_refresh_destroy(call->priv);
	call->priv = NULL;
}

int fyai_cmd_catalog_refresh(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_catalog_refresh_request *request;
	const char *provider;

	provider = catalog_refresh_provider(call, ctx,
					    fyai_cmd_arg_str(call, "provider"));
	if (!provider || !*provider) {
		fyai_error(ctx, "refresh: name a provider");
		return -1;
	}
	request = fyai_catalog_refresh_submit(ctx, provider,
					      catalog_refresh_complete, call);
	if (!request)
		return -1;
	call->priv = request;
	call->cleanup = catalog_refresh_cleanup;
	call->cancel = catalog_refresh_cancel;
	if (fyai_catalog_refresh_done(request)) {
		catalog_refresh_complete(request, call);
		*result = call->result;
		return call->rc;
	}
	return FYAI_CMD_PENDING;
}
