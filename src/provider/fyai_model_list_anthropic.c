/*
 * fyai_model_list_anthropic.c - the model list of the Anthropic API
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_model_list.h"

/*
 * {"data": [{"id", "display_name", "max_input_tokens", "max_tokens"}],
 * "has_more"}. Every listed model is a chat model that calls tools.
 */
static fy_generic anthropic_entries(struct fy_generic_builder *gb,
				    fy_generic doc, const char **whyp)
{
	fy_generic data, item, entry, limit, tools, caps, v, out;
	bool more;

	data = fy_get(doc, "data", fy_invalid);
	if (!fy_is_sequence(data)) {
		*whyp = "the model list has no data array";
		return fy_invalid;
	}
	/* A partial list would read as the removal of the rest. */
	more = fy_get(doc, "has_more", false);
	if (more) {
		*whyp = "the model list has more pages than one";
		return fy_invalid;
	}
	tools = fy_mapping(gb, "supported", true);
	caps = fy_mapping(gb, "tools", tools);
	out = fy_seq_empty;
	fy_foreach(item, data) {
		limit = fy_map_empty;
		v = fy_get(item, "max_input_tokens", fy_invalid);
		if (fy_is_int(v))
			limit = fy_assoc(gb, limit, "context", v);
		v = fy_get(item, "max_tokens", fy_invalid);
		if (fy_is_int(v))
			limit = fy_assoc(gb, limit, "output", v);
		entry = fy_mapping(gb,
			"id", fy_get(item, "id", fy_invalid),
			"type", "chat",
			"name", fy_get(item, "display_name", ""),
			"limit", limit,
			"capabilities", caps);
		out = fy_append(gb, out, entry);
	}
	if (!fy_is_valid(out))
		*whyp = "out of memory";
	return out;
}

static const char *const anthropic_headers[] = {
	"anthropic-version: 2023-06-01", NULL
};

const struct fyai_model_list fyai_model_list_anthropic = {
	.name = "anthropic",
	.key_header = "x-api-key",
	.headers = anthropic_headers,
	.flags = FYAI_ML_ADD_UNKNOWN,
	.entries = anthropic_entries,
};
