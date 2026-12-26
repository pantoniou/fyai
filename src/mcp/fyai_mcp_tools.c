/*
 * fyai_mcp_tools.c - the tools of fyai for its MCP servers and sources
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>
#include <strings.h>

#include "fyai_app.h"
#include "fyai_mcp_skills.h"
#include "fyai_mcp_state.h"
#include "fyai_skill.h"
#include "fyai_tool_registry.h"
#include "fyai_tools.h"
#include "utils.h"

#define MCP_SEARCH_RESULT_LIMIT 8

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

/*
 * source_start: the model starts an event source, an MCP server with the
 * Events extension on standard input and output. Its command runs
 * through /bin/sh under the tool sandbox, in @workdir, and lives for the
 * session; cancel stops it.
 */
static fy_generic mcp_source_start_tool(struct fyai_ctx *ctx, fy_generic args,
					bool *okp)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_mcp *mc = ctx->mcp;
	fy_generic name_v = fy_get(args, "name", fy_invalid);
	fy_generic command = fy_get(args, "command", fy_invalid);
	fy_generic workdir = fy_get(args, "workdir", fy_invalid), config;
	const char *name = fy_castp(&name_v, "");
	char *diag;

	*okp = false;
	if (!fyai_mcp_server_name_valid(name))
		return fy_value(gb, "tool error: name the source with letters, "
				"digits, '-' or '_'");
	if (!fy_is_string(command) || fy_empty(command))
		return fy_value(gb, "tool error: give the command of the source");
	if (fyai_mcp_has_server(mc, name))
		return fy_stringf(gb, "tool error: a source or MCP server named "
				  "'%s' exists already; use another name", name);
	config = fy_mapping(gb, "command", "/bin/sh",
		"args", fy_sequence(gb, "-c", command),
		"events", true, "_fyai_by_model", true);
	if (fy_is_string(workdir) && !fy_empty(workdir))
		config = fy_assoc(gb, config, "cwd", workdir);
	if (fyai_mcp_add(mc, name, config)) {
		diag = fyai_diag_string(mc->diag);
		fyai_diag_reset(mc->diag);
		return fy_stringf(gb, "tool error: the source could not start%s%s",
				  diag && *diag ? ": " : "", diag ? diag : "");
	}
	fyai_mcp_source_hold(mc, name);
	*okp = true;
	return fy_stringf(gb, "[source '%s' starting]\n"
		"Its events reach you between your tool calls, and its actions "
		"become tools when it is up. `wait` with `for: %s` holds your "
		"turn until its next event, `list` with kind `sources` shows it, "
		"and `cancel` stops it.", name, name);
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
		fyai_mcp_tool_activate(ctx->mcp, name);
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
	(void)gb;
	return fyai_mcp_has_resources(ctx->mcp) ? tool : fy_invalid;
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
