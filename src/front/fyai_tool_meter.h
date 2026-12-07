/* SPDX-License-Identifier: MIT */
#ifndef FYAI_TOOL_METER_H
#define FYAI_TOOL_METER_H

#include <stdbool.h>

#include <libfyaml/libfyaml-generic.h>

/*
 * Measure of how much of its subject a tool call covered, shown at the end
 * of its head row: the file window returned by a read, or the lines added
 * and removed by a patch. Stored head fragments serialize it as:
 *
 *   {kind: lines, first, last, total}	lines first..last, from 1
 *   {kind: bytes, first, last, total}	bytes first..last, last excluded
 *   {kind: diff, added, removed}
 *
 * Live tool bands carry the same meter beside their title.
 */
enum fyai_tool_meter_kind {
	FYAI_TOOL_METER_NONE,
	FYAI_TOOL_METER_LINES,
	FYAI_TOOL_METER_BYTES,
	FYAI_TOOL_METER_DIFF,
};

struct fyai_tool_meter {
	enum fyai_tool_meter_kind kind;
	long long first, last, total;	/* a window */
	long long added, removed;	/* a diff */
};

/* True when @m is displayable: a valid window within total, or a non-zero diff. */
bool fyai_tool_meter_shown(const struct fyai_tool_meter *m);

/* Serialize @m in @gb, or return fy_null if @m is not displayable. */
fy_generic fyai_tool_meter_generic(struct fy_generic_builder *gb,
				   const struct fyai_tool_meter *m);

/* Parse stored meter @v into @m; invalid or empty values clear @m. */
void fyai_tool_meter_parse(fy_generic v, struct fyai_tool_meter *m);

#endif
