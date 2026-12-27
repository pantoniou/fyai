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

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_json.h"

/* Collect parser diagnostics on the failed value instead of standard error. */
fy_generic fyut_parse_json_string(struct fy_generic_builder *gb, const char *str)
{
	return fy_parse(gb, str,
		FYOPPF_DISABLE_DIRECTORY |
		FYOPPF_INPUT_TYPE_STRING |
		FYOPPF_MODE_JSON |
		FYOPPF_COLLECT_DIAG,
		NULL);
}

fy_generic fyut_parse_json_string_size(struct fy_generic_builder *gb,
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

const char *fyut_emit_json_string(struct fy_generic_builder *gb, fy_generic v)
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

const char *fyut_emit_request_body(struct fy_generic_builder *gb, fy_generic request)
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

bool fyai_word_valid(const char *s, size_t max, const char *extra)
{
	size_t i;

	if (!s || !*s || strlen(s) > max)
		return false;
	for (i = 0; s[i]; i++)
		if (!isalnum((unsigned char)s[i]) && !strchr(extra, s[i]))
			return false;
	return true;
}

/* Resolve RFC 6901 JSON Pointer @ptr in @doc; return fy_invalid if absent. */
fy_generic fyai_json_pointer(fy_generic doc, const char *ptr)
{
	char token[256];
	const char *p = ptr;
	size_t n;
	char *end;
	long idx;

	if (!*p)
		return doc;
	while (*p == '/') {
		p++;
		for (n = 0; *p && *p != '/'; p++) {
			if (n + 1 >= sizeof(token))
				return fy_invalid;
			if (p[0] == '~' && (p[1] == '0' || p[1] == '1')) {
				token[n++] = p[1] == '0' ? '~' : '/';
				p++;
			} else {
				token[n++] = *p;
			}
		}
		token[n] = '\0';
		if (fy_is_mapping(doc)) {
			doc = fy_get(doc, (const char *)token, fy_invalid);
		} else if (fy_is_sequence(doc)) {
			/* RFC 6901: digits only, with no leading zero. */
			idx = strtol(token, &end, 10);
			if (!isdigit((unsigned char)*token) || *end || idx < 0 ||
			    (token[0] == '0' && token[1]) ||
			    (size_t)idx >= fy_len(doc))
				return fy_invalid;
			doc = fy_get_at(doc, (size_t)idx, fy_invalid);
		} else {
			return fy_invalid;
		}
		if (fy_is_invalid(doc))
			return fy_invalid;
	}
	return *p ? fy_invalid : doc;
}
