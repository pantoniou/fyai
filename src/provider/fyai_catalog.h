/*
 * fyai_catalog.h - provider/model catalogue access
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_CATALOG_H
#define FYAI_CATALOG_H

#include "fyai.h"

/*
 * The catalogue is the scrape-providers YAML document (models / providers /
 * agents sections), stored verbatim as the container root's catalog entry.
 * When the arena carries none, a snapshot embedded at build time is used.
 */

/*
 * The effective catalogue: the arena document when valid, else the embedded
 * snapshot, parsed one time into a builder that lives as long as the process;
 * @gb is not used. fy_invalid only on parse failure.
 */
fy_generic fyai_catalog_effective(fy_generic arena_catalog,
				  struct fy_generic_builder *gb);

/* models[] entry with name == @model, or fy_invalid */
fy_generic fyai_catalog_model(fy_generic cat, const char *model);

/* models[] entry, also accepting provider_model_id via providers[].models[] */
fy_generic fyai_catalog_resolved_model(fy_generic cat, const char *model);

/* True when @model_entry lists @cap in the controlled capabilities[]. */
bool fyai_catalog_model_has_cap(fy_generic model_entry, const char *cap);

static inline bool fyai_model_supports_temperature(fy_generic model_entry)
{
	return fy_is_invalid(model_entry) ||
	       (!fyai_catalog_model_has_cap(model_entry, "reasoning") &&
		!fyai_catalog_model_has_cap(model_entry, "reasoning_effort"));
}

/*
 * Reasoning models reject (or silently omit) logprobs, so token-extents
 * collection must not inject the params for them; the fallback chunk-extents
 * path applies instead. Same capability test as temperature today.
 */
static inline bool fyai_model_supports_logprobs(fy_generic model_entry)
{
	return fyai_model_supports_temperature(model_entry);
}

/*
 * The providers[] entry offering @model (by canonical_id or
 * provider_model_id). Optionally hands back the offering entry itself
 * (canonical_id/provider_model_id/pricing) via @offeringp.
 */
fy_generic fyai_catalog_provider_for_model(fy_generic cat, const char *model,
					   fy_generic *offeringp);

/* providers[] entry named @name, or fy_invalid */
fy_generic fyai_catalog_provider(fy_generic cat, const char *name);

/*
 * The offering of @provider for @model (matched by canonical_id or
 * provider_model_id), also handed back via @offeringp. fy_invalid when the
 * provider does not offer the model.
 */
fy_generic fyai_catalog_offering(fy_generic provider, const char *model,
				 fy_generic *offeringp);

/* endpoints[] entry of @provider for @api mode, or fy_invalid */
fy_generic fyai_catalog_endpoint(fy_generic provider, enum fyai_api_mode api);

/* True when an endpoint advertises a provider-hosted tool named @tool. */
bool fyai_catalog_endpoint_has_hosted_tool(fy_generic endpoint,
						const char *tool);

/*
 * The tool type that an endpoint declares the hosted tool @tool with, or
 * fy_invalid for the default of its protocol.
 */
fy_generic fyai_catalog_endpoint_hosted_tool_type(fy_generic endpoint,
						  const char *tool);

/*
 * The embedded catalogue schema, parsed one time into a builder that lives
 * as long as the process; @gb is not used.
 */
fy_generic fyai_catalog_schema(struct fy_generic_builder *gb);

/*
 * Check @doc against the catalogue schema and make it the catalogue of the
 * branch. fy_null removes the catalogue of the branch, which then uses the
 * embedded one. The model_info block of the configuration follows.
 */
/* @store, when valid, is published with the catalogue in one root. */
int fyai_catalog_commit(struct fyai_ctx *ctx, fy_generic doc,
			const char *origin, fy_generic store);

/* verb backends */
int fyai_catalog_import(struct fyai_ctx *ctx, const char *path);
/* The value at the slash path @path of the catalogue of the branch. */
int fyai_catalog_value(struct fyai_ctx *ctx, const char *path,
		       fy_generic *valuep);
int fyai_catalog_set(struct fyai_ctx *ctx, const char *path, const char *value);
int fyai_catalog_delete(struct fyai_ctx *ctx, const char *path);
/* Build and validate model and offering changes without publishing them. */
int fyai_catalog_patch_models_prepare(struct fyai_ctx *ctx,
		fy_generic changes, fy_generic *docp);
int fyai_catalog_validate(struct fyai_ctx *ctx);
int fyai_catalog_reset(struct fyai_ctx *ctx);
/* True when the built-in catalogue changed since the branch copied it. */
bool fyai_catalog_sync_pending(struct fyai_ctx *ctx);
/* Tell the user of a session when a sync is pending. */
void fyai_catalog_sync_notice(struct fyai_ctx *ctx);
/*
 * Merge the changes of the built-in catalogue into that of the branch. A value
 * that both changed stays as the branch has it. @summaryp says what was done.
 */
int fyai_catalog_sync(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		      fy_generic *summaryp);
/*
 * Run catalog_update/command and commit what it writes. With @count provider
 * names, merge only the providers and models that it describes.
 */
int fyai_catalog_update(struct fyai_ctx *ctx, const char *const *providers,
			size_t count, bool curated);

/*
 * Refresh one provider from its models_url list, with its API key only when
 * models_key says so. A successful refresh replaces the provider's offerings
 * and reconciles canonical models; a failed fetch or validation changes
 * nothing. @reportp takes the counts and the removed and skipped ids.
 */
bool fyai_catalog_refresh_merge(struct fy_generic_builder *gb,
				fy_generic cat, const char *provider,
				fy_generic api_doc, fy_generic *outp,
				fy_generic *reportp,
				char *why, size_t why_size);

struct fyai_catalog_refresh_request;
typedef void (*fyai_catalog_refresh_complete_fn)(
		struct fyai_catalog_refresh_request *request, void *userdata);

struct fyai_catalog_refresh_request *
fyai_catalog_refresh_submit(struct fyai_ctx *ctx, const char *provider,
			    fyai_catalog_refresh_complete_fn complete,
			    void *userdata);
bool fyai_catalog_refresh_done(
		const struct fyai_catalog_refresh_request *request);
/* Commit the refresh and build the result mapping in @gb. */
int fyai_catalog_refresh_collect(struct fyai_catalog_refresh_request *request,
				 struct fy_generic_builder *gb,
				 fy_generic *resultp);
void fyai_catalog_refresh_cancel(struct fyai_catalog_refresh_request *request);
void fyai_catalog_refresh_destroy(struct fyai_catalog_refresh_request *request);

/* Most names catalog_update/credentials gives the command. */
#define FYAI_CATALOG_ENV_KEEP_MAX	32
/* Most providers one session update selects. */
#define FYAI_CATALOG_UPDATE_PROVIDERS_MAX	32

/*
 * Start catalog_update/command in a tile of the work pane, for a session. The
 * program ends on its own; fyai_catalog_update_collect() commits what it
 * wrote. Collect it outside an event callback, between turns.
 */
struct fyai_catalog_update_request;
struct fyai_catalog_update_request *
fyai_catalog_update_submit(struct fyai_ctx *ctx, const char *const *providers,
			   size_t count, bool curated);
bool fyai_catalog_update_done(
		const struct fyai_catalog_update_request *request);
int fyai_catalog_update_collect(struct fyai_catalog_update_request *request);
void fyai_catalog_update_cancel(struct fyai_catalog_update_request *request);
void fyai_catalog_update_destroy(struct fyai_catalog_update_request *request);
/* Write the catalogue of the branch as YAML to the file @path. */
int fyai_catalog_export(struct fyai_ctx *ctx, const char *path);
/*
 * The catalogue of the branch, else the embedded snapshot; a notice says
 * which. The value is held by the arena or by the process.
 */
int fyai_catalog_document(struct fyai_ctx *ctx, fy_generic *catp);
/*
 * The value at the slash path @path of the catalogue of the branch, else of
 * the embedded snapshot: an item of a list is named by its name, as in
 * `providers/openai/models/gpt-5`. fy_invalid, with nothing reported, when
 * the path leads nowhere. The value is held by the arena or by the process.
 */
fy_generic fyai_catalog_at(struct fyai_ctx *ctx, const char *path);
/* The value at @path of @doc, borrowed from @doc. */
fy_generic fyai_catalog_doc_at(fy_generic doc, const char *path);

/* True when the provider has a usable credential or needs none. */
bool fyai_catalog_provider_available(struct fyai_ctx *ctx, const char *name);
/* With @available, list only providers that can run here or their models. */
fy_generic fyai_catalog_list_data(struct fyai_ctx *ctx,
				  struct fy_generic_builder *gb,
				  const char *what, bool available);
/*
 * The tools of the coding agent @agent, or of fyai itself, as Markdown; the
 * caller frees it. NULL with the cause raised.
 */
char *fyai_catalog_tools_markdown(struct fyai_ctx *ctx, const char *agent,
				  bool full);

#endif
