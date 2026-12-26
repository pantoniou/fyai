/*
 * fyai_mcp_catalog.c - the catalogue of the tools and resources of the servers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

#define MCP_DIRECT_TOOL_LIMIT 8
#define MCP_SEARCH_RESULT_LIMIT 8

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor);
static fy_generic mcp_resource_tool(struct fyai_ctx *ctx, fy_generic args,
				    bool *okp);

bool fyai_mcp_tool_name(const char *name)
{
	return name && !strncmp(name, MCP_PREFIX, sizeof(MCP_PREFIX) - 1) &&
		strstr(name + sizeof(MCP_PREFIX) - 1, "__");
}

fy_generic fyai_mcp_tools(struct fyai_mcp *mc)
{
	return fy_is_valid(mc->tools) ? mc->tools : fy_seq_empty;
}

bool fyai_mcp_enabled(const struct fyai_mcp *mc)
{
	return mc->cfg->mcp_enabled || mc->invocation;
}

bool fyai_mcp_deferred(struct fyai_mcp *mc)
{
	return fyai_mcp_enabled(mc) &&
		fy_len(fyai_mcp_tools(mc)) > MCP_DIRECT_TOOL_LIMIT;
}

bool fyai_mcp_tool_active(struct fyai_mcp *mc, const char *name)
{
	fy_generic item;

	if (!fy_is_valid(mc->active_tools))
		return false;
	fy_foreach(item, mc->active_tools)
		if (fy_equal(item, name))
			return true;
	return false;
}

static bool mcp_contains_case(const char *haystack, const char *needle)
{
	size_t len = strlen(needle);

	for (; *haystack; haystack++)
		if (!strncasecmp(haystack, needle, len))
			return true;
	return false;
}

/* A search activates only the returned schemas for later model requests. */
static fy_generic fyai_mcp_tool_search(struct fyai_ctx *ctx, fy_generic args,
				       bool *okp)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic query_v = fy_get(args, "query", fy_invalid);
	fy_generic tools = fyai_mcp_tools(ctx->mcp), tool, fn, out = fy_seq_empty;
	const char *query = fy_castp(&query_v, "");
	const char *name, *description;
	size_t count = 0;
	bool more = false;

	*okp = false;
	if (!*query)
		return fy_value(gb, "tool error: query is empty");
	if (strlen(query) > 128)
		return fy_value(gb, "tool error: query exceeds 128 bytes");
	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		name = fy_get(fn, "name", "");
		description = fy_get(fn, "description", "");
		if (!fyai_skill_tool_allowed(ctx, name))
			continue;
		if (!mcp_contains_case(name, query) &&
		    !mcp_contains_case(description, query))
			continue;
		if (count == MCP_SEARCH_RESULT_LIMIT) {
			more = true;
			break;
		}
		out = fy_append(gb, out, fy_mapping(gb,
			"name", name, "description",
			fy_stringf(gb, "%.256s", description)));
		if (!fyai_mcp_tool_active(ctx->mcp, name)) {
			if (!fy_is_valid(ctx->mcp->active_tools))
				ctx->mcp->active_tools = fy_seq_empty;
			ctx->mcp->active_tools = fy_append(ctx->arena->gb,
				ctx->mcp->active_tools, fy_value(ctx->arena->gb, name));
		}
		count++;
	}
	if (count && fyai_request_state_apply(ctx))
		return fy_value(gb, "tool error: could not activate MCP tools");
	*okp = true;
	return fy_mapping(gb, "tools", out,
		"more", more,
		"total", (long long)fy_len(tools));
}

static fy_generic mcp_search_describe(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb,
				     fy_generic tool)
{
	(void)gb;
	return fyai_mcp_deferred(ctx->mcp) ? tool : fy_invalid;
}

static fy_generic mcp_resource_describe(struct fyai_ctx *ctx,
				       struct fy_generic_builder *gb,
				       fy_generic tool)
{
	struct fyai_mcp_ctx *mcp;

	(void)gb;
	for (mcp = ctx->mcp->conns; mcp; mcp = mcp->next)
		if (mcp->state == MCP_SRV_READY && mcp->resources_supported)
			return tool;
	return fy_invalid;
}

static void mcp_search_head(struct fyai_ctx *ctx, FILE *mf,
			    struct fy_generic_builder *gb, fy_generic args,
			    int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**tool search** %s\n\n", fy_get(args, "query", ""));
}

static void mcp_resource_head(struct fyai_ctx *ctx, FILE *mf,
			      struct fy_generic_builder *gb, fy_generic args,
			      int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**MCP resource** %s %s\n\n",
		fy_get(args, "server", ""),
		fy_get(args, "operation", ""));
}

static void mcp_source_start_head(struct fyai_ctx *ctx, FILE *mf,
				  struct fy_generic_builder *gb, fy_generic args,
				  int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic name = fy_get(args, "name", fy_invalid);
	fy_generic command = fy_get(args, "command", fy_invalid);

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**source_start** %s: `%s`\n\n", fy_castp(&name, "?"),
		fy_castp(&command, ""));
}

const struct fyai_tool_def fyai_mcp_defs[] = {
	{ .name = "source_start", .run = mcp_source_start_tool,
	  .head = mcp_source_start_head,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_NOT_FOR_CHILD,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "tool_search", .run = fyai_mcp_tool_search,
	  .head = mcp_search_head, .describe = mcp_search_describe,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_WITH_MCP },
	{ .name = "mcp_resource", .run = mcp_resource_tool,
	  .head = mcp_resource_head, .describe = mcp_resource_describe,
	  .waits = fyai_mcp_skill_gates_resource,
	  .start = fyai_mcp_skill_resource_start,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_WITH_MCP },
};
const size_t fyai_mcp_defs_count = ARRAY_SIZE(fyai_mcp_defs);

/*
 * The pages of a relist are gathered apart. The list in use stays whole, for
 * the calls that run meanwhile.
 */
static void mcp_tools_relist_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic result)
{
	fy_generic tools = mcp->tools, raw = mcp->tools_raw;

	mcp->tools = mcp->tools_new;
	mcp->tools_raw = mcp->tools_raw_new;
	mcp_startup_collect(mcp, result);
	mcp->tools_new = mcp->tools;
	mcp->tools_raw_new = mcp->tools_raw;
	mcp->tools = tools;
	mcp->tools_raw = raw;
}

static void mcp_tools_relist_done(struct jsonrpc_request *req, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic result = jsonrpc_request_result(req);
	bool ok = jsonrpc_request_ok(req), more = false;
	char *cursor = NULL;

	if (ok) {
		mcp_tools_relist_collect(mcp, result);
		cursor = strdup(fy_get(result, "nextCursor", ""));
		ok = cursor != NULL;
	}
	jsonrpc_request_destroy(req);
	mcp->tools_relist = NULL;
	if (ok && *cursor) {
		more = mcp_tools_relist_submit(mcp, cursor);
		ok = more;
	}
	free(cursor);
	if (more)
		return;
	if (ok) {
		mcp->tools = mcp->tools_new;
		mcp->tools_raw = mcp->tools_raw_new;
		if (mcp->events_supported)
			mcp_actions_apply(mcp);
		if (mc->cfg->mcp_logging)
			(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp",
				fy_mapping("event", "tools_changed", "server",
					   mcp->name, "tools",
					   (long long)fy_len(mcp->tools)));
		fyai_mcp_publish_tools(fyai_mcp_state_ctx(mc));
		(void)fyai_request_state_apply(fyai_mcp_state_ctx(mc));
	} else
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
	mcp->tools_new = mcp->tools_raw_new = fy_invalid;
	if (mcp->tools_dirty)
		mcp_tools_relist(mcp);
}

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;

	if (!gb)
		return false;
	params = cursor ? fy_mapping(gb, "cursor", cursor) : fy_map_empty;
	params = mcp_request_params(mcp, gb, params);
	mcp->tools_relist = jsonrpc_request_submit(mcp->conn, "tools/list",
		params, jsonrpc_conn_next_id(mcp->conn), false,
		mcp_tools_relist_done, mcp);
	return mcp->tools_relist != NULL;
}

/* The server changed its tools: list them again, from the first page. */
void mcp_tools_relist(struct fyai_mcp_ctx *mcp)
{
	if (mcp->state != MCP_SRV_READY)
		return;
	/* The pages in flight can be of the list before this change. */
	mcp->tools_dirty = mcp->tools_relist != NULL;
	if (mcp->tools_relist)
		return;
	mcp->tools_new = fy_seq_empty;
	mcp->tools_raw_new = fy_invalid;
	if (!mcp_tools_relist_submit(mcp, NULL))
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
}

/* Release what the event source holds, before the connection goes. */

/*
 * A resource request is submitted by the tool group, which runs it beside the
 * other calls. The registry entry only names the tool.
 */
static fy_generic mcp_resource_tool(struct fyai_ctx *ctx, fy_generic args,
				    bool *okp)
{
	(void)args;
	*okp = false;
	return fy_value(ctx->transient->gb,
			"tool error: mcp_resource runs in a tool group");
}
