/* SPDX-License-Identifier: MIT */
#include <string.h>

#include "fyai_tool_meter.h"
#include "fyai_tool_registry.h"
#include "fyai_tools.h"

struct fyai_tool_table {
	const struct fyai_tool_def *defs;
	const size_t *count;
};

static const struct fyai_tool_table tables[] = {
	{ fyai_tools_defs, &fyai_tools_defs_count },
	{ fyai_wait_defs, &fyai_wait_defs_count },
	{ fyai_agent_defs, &fyai_agent_defs_count },
	{ fyai_monitor_defs, &fyai_monitor_defs_count },
	{ fyai_display_defs, &fyai_display_defs_count },
	{ fyai_skill_defs, &fyai_skill_defs_count },
	{ fyai_mcp_defs, &fyai_mcp_defs_count },
	{ fyai_structured_defs, &fyai_structured_defs_count },
	{ fyai_settings_defs, &fyai_settings_defs_count },
	{ fyai_fleet_defs, &fyai_fleet_defs_count },
	{ fyai_history_defs, &fyai_history_defs_count },
	{ fyai_decide_defs, &fyai_decide_defs_count },
};

const struct fyai_tool_def *fyai_tool_at(size_t index)
{
	size_t i;

	for (i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
		if (index < *tables[i].count)
			return &tables[i].defs[index];
		index -= *tables[i].count;
	}
	return NULL;
}

const struct fyai_tool_def *fyai_tool_find(const char *name)
{
	const struct fyai_tool_def *def;
	size_t i;

	if (!name)
		return NULL;
	name = fyai_tool_name_canonical(name);
	for (i = 0; (def = fyai_tool_at(i)); i++)
		if (!strcmp(def->name, name))
			return def;
	return NULL;
}

void fyai_tool_meter_of(const char *name, fy_generic args, fy_generic result,
			bool ok, struct fyai_tool_meter *m)
{
	const struct fyai_tool_def *def = fyai_tool_find(name);
	const char *text;
	fy_generic words;

	memset(m, 0, sizeof(*m));
	if (!ok || !def || !def->meter || !fy_is_mapping(args))
		return;
	/* @text can point into @result: use it only in this frame. */
	text = fy_is_string(result) ? fy_castp(&result, "") : NULL;
	/* A result of parts, an image with its words, is measured by its words. */
	if (!text && fy_is_sequence(result) && fy_len(result)) {
		words = fy_get(fy_get_at(result, 0), "text", fy_invalid);
		text = fy_is_string(words) ? fy_castp(&words, "") : NULL;
	}
	def->meter(args, text, m);
}

bool fyai_tool_has(const char *name, unsigned int flag)
{
	const struct fyai_tool_def *def = fyai_tool_find(name);

	return def && (def->flags & flag);
}
