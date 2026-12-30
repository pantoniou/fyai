/*
 * fyai_tool_spec.c - built-in tool specifications (data/tools.yaml)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>

#include "fyai.h"
#include "fyai_uimodel.h"
#include "fyai_agent.h"
#include "fyai_cmd.h"
#include "fyai_config.h"
#include "fyai_skill.h"
#include "fyai_tool_spec.h"
#include "fyai_tool_registry.h"
#include "fyai_tool_template.h"
#include "fyai_view.h"

/* The embedded data/tools.yaml document. */
#include "embedded_tools.inc"

fy_generic make_tools(struct fyai_ctx *ctx)
{
	fy_generic_sized_string embedded;
	fy_generic tools;

	embedded.data = (const char *)FYAI_EMBEDDED_TOOLS;
	embedded.size = FYAI_EMBEDDED_TOOLS_LEN;
	tools = fy_parse(ctx->cfg->gb, embedded,
			 FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING,
			 NULL);
	return assert_valid_generic(tools,
				    "Unable to parse embedded tools (data/tools.yaml)");
}

/* Add configured personas to the agent tool description. */
static fy_generic tools_describe_personas(struct fyai_ctx *ctx, fy_generic tool)
{
	struct fy_generic_builder *gb = ctx->cfg->gb;
	fy_generic personas, key, val, props, prop, params, fn;
	const char *list = "";
	const char *desc;

	personas = fy_get(fy_get(ctx->cfg->config_doc, "agent"), "personas",
			  fy_invalid);
	if (!fy_is_mapping(personas))
		return tool;
	fy_foreach_key_value(key, val, personas) {
		desc = fy_get(val, "description", "");
		list = fy_sprintfa("%s\n- `%s`%s%s", list,
				   fy_castp(&key, "?"),
				   *desc ? ": " : "", desc);
	}
	if (!*list)
		return tool;

	fn = fy_get(tool, "function");
	params = fy_get(fn, "parameters");
	props = fy_get(params, "properties");
	prop = fy_get(props, "persona");
	prop = fy_assoc(gb, prop, fy_value(gb, "description"),
		fy_stringf(gb,
			"Optional named persona for the sub-agent. Available:%s",
			list));
	props = fy_assoc(gb, props, fy_value(gb, "persona"), prop);
	/* Each level is built apart: a nested builder call expands to megabytes. */
	params = fy_mapping(gb,
		"type", fy_get(params, "type"),
		"properties", props,
		"required", fy_get(params, "required"),
		"additionalProperties", fy_get(params, "additionalProperties"));
	fn = fy_mapping(gb,
		"name", fy_get(fn, "name"),
		"description", fy_get(fn, "description"),
		"parameters", params);
	return fy_mapping(gb, "type", fy_get(tool, "type"), "function", fn);
}

/* A run that cannot isolate a sub-agent does not offer the parameter that asks for it. */
static fy_generic tools_strip_isolated(struct fyai_ctx *ctx, fy_generic tool)
{
	struct fy_generic_builder *gb = ctx->cfg->gb;
	fy_generic fn = fy_get(tool, "function"), params = fy_get(fn, "parameters");
	fy_generic props = fy_get(params, "properties");

	props = fy_disassoc(gb, props, "isolated");
	params = fy_assoc(gb, params, "properties", props);
	fn = fy_assoc(gb, fn, "parameters", params);
	return fy_assoc(gb, tool, "function", fn);
}

static bool fyai_tool_spec_needs_update(struct fyai_ctx *ctx)
{
	return fy_is_invalid(ctx->toolspec->spec) ||
	       ctx->toolspec->generation != ctx->cfg->config_generation ||
	       ctx->toolspec->spec_skills != ctx->bstate->skills.v ||
	       ctx->toolspec->spec_allow != ctx->toolspec->allow.v ||
	       ctx->toolspec->agent_child != fyai_agent_delegated(ctx) ||
	       ctx->toolspec->spec_consumed != fyai_uimodel_consumed(ctx) ||
	       ctx->toolspec->agent_restricted !=
		(ctx->cfg->agent_child && !ctx->astate->execution);
}

/* Select question and delegation tools for the current session owner. */
fy_generic make_tools_filtered(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb = ctx->cfg->gb;
	const struct fyai_tool_def *def;
	fy_generic tools, tool, fn, name, out;
	bool isolation, delegated;

	if (!fyai_tool_spec_needs_update(ctx))
		return ctx->toolspec->spec;

	tools = make_tools(ctx);
	delegated = fyai_agent_delegated(ctx);
	isolation = fyai_view_isolation_available(ctx);
	out = fy_seq_empty;
	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		name = fy_get(fn, "name");
		def = fyai_tool_find(fy_castp(&name, ""));
		/* A skill run offers only the tools of its skill. */
		if (!fyai_skill_tool_allowed(ctx, fy_castp(&name, "")))
			continue;
		/* No person answers a question of a protocol client. A client
		 * that draws the UI model has the input area of the user, and
		 * does. */
		if ((ctx->cfg->acp_worker ||
		     fyai_cmd_state_is(&ctx->cfg->cmd.reg, "claude-sdk")) &&
		    (!fyai_uimodel_consumed(ctx) || ctx->cfg->agent_child) &&
		    fy_equal(name, "ask_user"))
			continue;
		if (def && def->describe) {
			tool = def->describe(ctx, gb, tool);
			if (fy_is_invalid(tool))
				continue;
		}
		if (!delegated &&
		    fyai_tool_has(fy_castp(&name, ""), FYAI_TOOL_CHILD_ONLY))
			continue;
		if (delegated &&
		    fyai_tool_has(fy_castp(&name, ""), FYAI_TOOL_ROOT_ONLY))
			continue;
		if (!isolation && fy_equal(name, "project_view"))
			continue;
		if (!isolation && fy_equal(name, "agent"))
			tool = tools_strip_isolated(ctx, tool);
		if (fy_equal(name, "agent"))
			tool = tools_describe_personas(ctx, tool);
		out = fy_append(gb, out, fyai_tool_template_expand(ctx, tool));
	}
	tools = assert_valid_generic(fy_gb_internalize(gb, out),
				     "Unable to describe personas");

	if (ctx->cfg->agent_child && !ctx->astate->execution) {
		out = fy_seq_empty;
		fy_foreach(tool, tools) {
			fn = fy_get(tool, "function");
			name = fy_get(fn, "name");
			/* A delegated agent cannot manage its parent's agents. */
			if (fyai_tool_has(fy_castp(&name, ""),
					  FYAI_TOOL_NOT_FOR_CHILD))
				continue;
			out = fy_append(gb, out, tool);
		}
		out = assert_valid_generic(fy_gb_internalize(gb, out),
					   "Unable to filter agent tools");
	} else
		out = tools;

	ctx->toolspec->spec = out;
	ctx->toolspec->generation = ctx->cfg->config_generation;
	ctx->toolspec->spec_skills = ctx->bstate->skills.v;
	ctx->toolspec->spec_allow = ctx->toolspec->allow.v;
	ctx->toolspec->agent_child = delegated;
	ctx->toolspec->spec_consumed = fyai_uimodel_consumed(ctx);
	ctx->toolspec->agent_restricted =
		ctx->cfg->agent_child && !ctx->astate->execution;
	return out;
}
