/* SPDX-License-Identifier: MIT */
/*
 * `history_search` tool: search the turns of the session, those that a
 * compaction replaced, and those of the branches below it. The work is in
 * src/tools/fyai_history.c, which the `history search` command shares.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_history.h"
#include "fyai_tool_registry.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_TOOLS

/* Format and clear ctx diagnostics as a tool error string for the model. */
static fy_generic history_tool_failed(struct fyai_ctx *ctx,
				      struct fy_generic_builder *gb)
{
	char *diag = fyai_diag_string(fyai_ctx_diag(ctx));
	fy_generic text;

	text = fy_stringf(gb, "history_search: %s",
			  diag && *diag ? diag : "the call failed");
	free(diag);
	fyai_diag_reset(fyai_ctx_diag(ctx));
	return text;
}

static fy_generic history_tool_run(struct fyai_ctx *ctx, fy_generic args,
				   bool *okp)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_history_query q;
	fy_generic action = fy_get(args, "action", fy_invalid), out, rows;
	const char *text;
	int rc;

	*okp = false;
	memset(&q, 0, sizeof(q));
	q.scope = fyai_history_scope_parse(fy_get(args, "scope", ""));
	q.branches = fyai_history_branches_parse(fy_get(args, "branches", ""));
	q.role = fyai_history_role_parse(fy_get(args, "role", ""));
	if (q.scope < 0 || q.branches < 0 || q.role < 0)
		return fy_value(gb, "history_search: unknown scope, branches "
				"or role");
	q.query = fy_get(args, "query", (const char *)NULL);
	q.limit = fy_get(args, "limit", 0LL);

	if (fy_equal(action, "search")) {
		rc = fyai_history_search(ctx, gb, &q, &rows);
		out = fy_mapping(gb, "found", rows);
	} else if (fy_equal(action, "read")) {
		rc = fyai_history_read(ctx, gb,
				       fy_get(args, "branch", (const char *)NULL),
				       fy_get(args, "turn", -1LL), &out);
	} else {
		return fy_value(gb, "history_search: the action is search or "
				"read");
	}
	if (rc)
		return history_tool_failed(ctx, gb);
	text = fyut_emit_json_string(gb, out);
	if (!text)
		return fy_value(gb, "history_search: the answer could not be "
				"written");
	*okp = true;
	return fy_value(gb, text);
}

static void history_tool_head(struct fyai_ctx *ctx, FILE *mf,
			      struct fy_generic_builder *gb, fy_generic args,
			      int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic action = fy_get(args, "action", fy_invalid);
	const char *q = fy_get(args, "query", "");
	char buf[64];
	size_t i;

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**history_search** %s",
		fy_any_equal(action, "search", "read") ?
		fy_castp(&action, "") : "?");
	for (i = 0; q[i] && i < sizeof(buf) - 1; i++)
		buf[i] = (unsigned char)q[i] < 0x20 || q[i] == '`' ? ' ' : q[i];
	buf[i] = '\0';
	if (*buf)
		fprintf(mf, " `%s`", buf);
}

const struct fyai_tool_def fyai_history_defs[] = {
	{ .name = "history_search", .run = history_tool_run,
	  .head = history_tool_head, .flags = FYAI_TOOL_PARENT },
};
const size_t fyai_history_defs_count = ARRAY_SIZE(fyai_history_defs);
