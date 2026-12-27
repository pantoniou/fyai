/* SPDX-License-Identifier: MIT */
/*
 * `/event`: inject a synthetic event into any configured MCP event source or
 * built-in source (`agents`, `fleet`, `monitor`, `subagents`) to test routing.
 */
#define FYAI_MODULE FYAIEM_UNKNOWN
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_agents_source.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_evcore.h"
#include "fyai_fleet_watch.h"
#include "fyai_monitor_source.h"
#include "fyai_subagents_source.h"
#include "fyai_tools.h"

/* Built-in event source names for completion and error reporting. */
const char *const fyai_event_builtin_sources[] = {
	"agents", "fleet", "monitor", "subagents", NULL
};

/*
 * Return the event core for built-in source @name on @ctx, initializing it
 * lazily on first use. Returns NULL and sets *@why if unavailable.
 */
static struct fyai_evcore *event_builtin(struct fyai_ctx *ctx, const char *name,
					 const char **why)
{
	struct fyai_evcore *core = NULL;

	*why = NULL;
	if (!strcmp(name, "monitor")) {
		core = fyai_monitor_source_core(ctx);
	} else if (!strcmp(name, "subagents")) {
		core = fyai_subagents_source_core(ctx);
	} else if (!strcmp(name, "fleet")) {
		core = ctx->fleet ? fyai_fleet_event_core(ctx) : NULL;
	} else if (!strcmp(name, "agents")) {
		if (!ctx->agents_src)
			*why = "this session takes no messages of other "
			       "sessions";
		else
			core = fyai_agents_source_core(ctx->agents_src, ctx);
	}
	if (!core && !*why)
		*why = "the source cannot start";
	return core;
}

int fyai_cmd_event(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "source");
	const char *kind = fyai_cmd_arg_str(call, "kind");
	const char *text = fyai_cmd_arg_str(call, "data"), *id = NULL;
	const char *want = fyai_cmd_arg_str(call, "id"), *why;
	struct fy_generic_builder *gb;
	struct fyai_evcore *core;
	char problem[256];
	fy_generic data;
	size_t i;

	data = text ? fyut_parse_json_string(call->gb, text) : fy_invalid;
	fyai_error_check(ctx, fy_is_mapping(data), err,
			 "event: the data of an event is a JSON object");
	/*
	 * Prefer user-configured MCP sources over built-in sources when names
	 * collide.
	 */
	if (ctx->mcp && fyai_mcp_is_source(ctx->mcp, name)) {
		if (fyai_mcp_event_inject(ctx->mcp, name, kind, want, data,
					  &id))
			return -1;
		goto done;
	}
	for (i = 0; fyai_event_builtin_sources[i]; i++)
		if (!strcmp(fyai_event_builtin_sources[i], name))
			break;
	fyai_error_check(ctx, fyai_event_builtin_sources[i], err,
			 "event: '%s' is no event source of this session; the "
			 "built-in sources are agents, fleet, monitor and subagents", name);
	core = event_builtin(ctx, name, &why);
	fyai_error_check(ctx, core, err, "event: %s: %s", name, why);
	gb = fyai_ctx_transient_gb(ctx);
	fyai_error_check(ctx, gb, err, "event: cannot make the event");
	fyai_error_check(ctx, !fyai_evcore_inject(core, gb, kind, want, data, &id,
						  problem, sizeof(problem)),
			 err, "event: %s: %s", name, problem);
done:
	*result = fy_mapping(call->gb, "source", name, "id", id);
	return 0;
err:
	return -1;
}
