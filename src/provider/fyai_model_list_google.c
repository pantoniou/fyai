/*
 * fyai_model_list_google.c - the model list of the Gemini API
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>

#include "fyai_model_list.h"

/*
 * {"models": [{"name": "models/ID", "supportedGenerationMethods", ...}],
 * "nextPageToken"}.
 */
static fy_generic google_entries(struct fy_generic_builder *gb, fy_generic doc,
				 const char **whyp)
{
	fy_generic data, item, name, method, entry, limit, v, out;
	const char *id, *token;
	bool chat;

	data = fy_get(doc, "models", fy_invalid);
	if (!fy_is_sequence(data)) {
		*whyp = "the model list has no models array";
		return fy_invalid;
	}
	token = fy_get(doc, "nextPageToken", "");
	if (*token) {
		*whyp = "the model list has more pages than one";
		return fy_invalid;
	}
	out = fy_seq_empty;
	fy_foreach(item, data) {
		name = fy_get(item, "name", fy_invalid);
		id = fy_castp(&name, "");
		if (!strncmp(id, "models/", 7))
			id += 7;
		chat = false;
		fy_foreach(method, fy_get(item, "supportedGenerationMethods",
					  fy_seq_empty))
			chat = chat || fy_equal(method, "generateContent");
		limit = fy_map_empty;
		v = fy_get(item, "inputTokenLimit", fy_invalid);
		if (fy_is_int(v))
			limit = fy_assoc(gb, limit, "context", v);
		v = fy_get(item, "outputTokenLimit", fy_invalid);
		if (fy_is_int(v))
			limit = fy_assoc(gb, limit, "output", v);
		entry = fy_mapping(gb,
			"id", fy_gb_intern_string(gb, id),
			"type", chat ? "chat" : "other",
			"name", fy_get(item, "displayName", ""),
			"limit", limit);
		out = fy_append(gb, out, entry);
	}
	if (!fy_is_valid(out))
		*whyp = "out of memory";
	return out;
}

const struct fyai_model_list fyai_model_list_google = {
	.name = "google",
	.key_header = "x-goog-api-key",
	.entries = google_entries,
};
