/*
 * fyai_mcp_catalog.c - the catalogue of the tools and resources of the servers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

#define MCP_DIRECT_TOOL_LIMIT 8

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor);

bool fyai_mcp_tool_name(const char *name)
{
	return name && !strncmp(name, FYMCP_PREFIX, sizeof(FYMCP_PREFIX) - 1) &&
		strstr(name + sizeof(FYMCP_PREFIX) - 1, "__");
}

fy_generic fyai_mcp_tools(struct fyai_mcp *mc)
{
	return fy_is_valid(mc->tools) ? mc->tools : fy_seq_empty;
}

bool fyai_mcp_enabled(const struct fyai_mcp *mc)
{
	return fymcp_options(mc).enabled || mc->invocation;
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
	fymcp_startup_collect(mcp, result);
	mcp->tools_new = mcp->tools;
	mcp->tools_raw_new = mcp->tools_raw;
	mcp->tools = tools;
	mcp->tools_raw = raw;
}

static void mcp_tools_relist_done(struct fyrpc_request *req, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	fy_generic result = fyrpc_request_result(req);
	bool ok = fyrpc_request_ok(req), more = false;
	char *cursor = NULL;

	if (ok) {
		mcp_tools_relist_collect(mcp, result);
		cursor = strdup(fy_get(result, "nextCursor", ""));
		ok = cursor != NULL;
	}
	fyrpc_request_destroy(req);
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
			fymcp_actions_apply(mcp);
		if (fymcp_options(mc).logging)
			mc->host->log(mc->host_data,
				fy_mapping("event", "tools_changed", "server",
					   mcp->name, "tools",
					   (long long)fy_len(mcp->tools)));
		fyai_mcp_publish_tools(mc);
		(void)mc->host->tools_apply(mc->host_data);
	} else
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
	mcp->tools_new = mcp->tools_raw_new = fy_invalid;
	if (mcp->tools_dirty)
		fymcp_tools_relist(mcp);
}

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;

	if (!gb)
		return false;
	params = cursor ? fy_mapping(gb, "cursor", cursor) : fy_map_empty;
	params = fymcp_request_params(mcp, gb, params);
	mcp->tools_relist = fyrpc_request_submit(mcp->conn, "tools/list",
		params, fyrpc_conn_next_id(mcp->conn), false,
		mcp_tools_relist_done, mcp);
	return mcp->tools_relist != NULL;
}

/* The server changed its tools: list them again, from the first page. */
void fymcp_tools_relist(struct fyai_mcp_ctx *mcp)
{
	if (mcp->state != FYMCP_SRV_READY)
		return;
	/* The pages in flight can be of the list before this change. */
	mcp->tools_dirty = mcp->tools_relist != NULL;
	if (mcp->tools_relist)
		return;
	mcp->tools_new = fy_seq_empty;
	mcp->tools_raw_new = fy_invalid;
	if (!mcp_tools_relist_submit(mcp, NULL))
		fyai_diag_type(fymcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
}

bool fyai_mcp_has_resources(struct fyai_mcp *mc)
{
	const struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (mcp->state == FYMCP_SRV_READY && mcp->resources_supported)
			return true;
	return false;
}

void fyai_mcp_tool_activate(struct fyai_mcp *mc, const char *name)
{
	struct fy_generic_builder *gb = fymcp_arena_gb(mc);

	if (fyai_mcp_tool_active(mc, name))
		return;
	if (!fy_is_valid(mc->active_tools))
		mc->active_tools = fy_seq_empty;
	mc->active_tools = fy_append(gb, mc->active_tools, fy_value(gb, name));
}
