/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_DISPLAY

#include <string.h>

#include "fyai_tool_meter.h"

bool fyai_tool_meter_shown(const struct fyai_tool_meter *m)
{
	if (!m)
		return false;
	switch (m->kind) {
	case FYAI_TOOL_METER_LINES:
		return m->first >= 1 && m->first <= m->last &&
		       m->last <= m->total;
	case FYAI_TOOL_METER_BYTES:
		return m->first >= 0 && m->first < m->last &&
		       m->last <= m->total;
	case FYAI_TOOL_METER_DIFF:
		return m->added > 0 || m->removed > 0;
	case FYAI_TOOL_METER_NONE:
		break;
	}
	return false;
}

fy_generic fyai_tool_meter_generic(struct fy_generic_builder *gb,
				   const struct fyai_tool_meter *m)
{
	if (!fyai_tool_meter_shown(m))
		return fy_null;
	if (m->kind == FYAI_TOOL_METER_DIFF)
		return fy_mapping(gb, "kind", "diff", "added", m->added,
				  "removed", m->removed);
	return fy_mapping(gb, "kind",
			  m->kind == FYAI_TOOL_METER_LINES ? "lines" : "bytes",
			  "first", m->first, "last", m->last,
			  "total", m->total);
}

void fyai_tool_meter_parse(fy_generic v, struct fyai_tool_meter *m)
{
	const char *kind = fy_get(v, "kind", "");

	memset(m, 0, sizeof(*m));
	if (!strcmp(kind, "diff")) {
		m->kind = FYAI_TOOL_METER_DIFF;
		m->added = fy_get(v, "added", 0LL);
		m->removed = fy_get(v, "removed", 0LL);
	} else if (!strcmp(kind, "lines") || !strcmp(kind, "bytes")) {
		m->kind = !strcmp(kind, "lines") ? FYAI_TOOL_METER_LINES :
						   FYAI_TOOL_METER_BYTES;
		m->first = fy_get(v, "first", 0LL);
		m->last = fy_get(v, "last", 0LL);
		m->total = fy_get(v, "total", 0LL);
	}
	/* Discard invalid or empty stored meter values. */
	if (!fyai_tool_meter_shown(m))
		memset(m, 0, sizeof(*m));
}
