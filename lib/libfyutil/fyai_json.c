/*
 * fyai_json.c - JSON text of generics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif


#include "fyai_json.h"

/* Collect parser diagnostics on the failed value instead of standard error. */
fy_generic parse_json_string(struct fy_generic_builder *gb, const char *str)
{
	return fy_parse(gb, str,
		FYOPPF_DISABLE_DIRECTORY |
		FYOPPF_INPUT_TYPE_STRING |
		FYOPPF_MODE_JSON |
		FYOPPF_COLLECT_DIAG,
		NULL);
}

fy_generic parse_json_string_size(struct fy_generic_builder *gb,
				  const char *str, size_t len)
{
	const fy_generic_sized_string szstr = {
		.data = str,
		.size = len,
	};

	return fy_parse(gb, szstr,
		FYOPPF_DISABLE_DIRECTORY |
		FYOPPF_INPUT_TYPE_STRING |
		FYOPPF_MODE_JSON |
		FYOPPF_COLLECT_DIAG,
		NULL);
}

const char *emit_json_string(struct fy_generic_builder *gb, fy_generic v)
{
	fy_generic emitted;
	const char *body;

	emitted = fy_emit(gb, v,
		FYOPEF_DISABLE_DIRECTORY |
		FYOPEF_MODE_JSON |
		FYOPEF_STYLE_COMPACT |
		FYOPEF_WIDTH_INF |
		FYOPEF_NO_ENDING_NEWLINE,
		NULL);

	if (fy_is_invalid(emitted))
		return NULL;

	/* intern while `emitted` is still in scope: a short result lives
	 * inline in the generic word itself (see CLAUDE.md on fy_cast) */
	body = fy_castp(&emitted, "");
	return fy_gb_intern_string(gb, body);
}

const char *emit_request_body(struct fy_generic_builder *gb, fy_generic request)
{
	fy_generic emitted;
	const char *body;

	emitted = fy_emit(gb, request,
		FYOPEF_DISABLE_DIRECTORY |
		FYOPEF_MODE_JSON |
		FYOPEF_STYLE_COMPACT |
		FYOPEF_WIDTH_INF |
		FYOPEF_NO_ENDING_NEWLINE,
		NULL);

	if (fy_is_invalid(emitted))
		return NULL;

	body = fy_castp(&emitted, "");
	if (!*body)
		return NULL;

	return fy_gb_intern_string(gb, body);
}
