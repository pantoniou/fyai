/*
 * fyai_model_list_openai.c - the model list of the OpenAI API and its kind
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_model_list.h"

/*
 * {"data": [{"id"}]}: identities only, so the catalogue keeps what it knows
 * and an unknown id is not added. Some providers add supports_chat.
 */
static fy_generic openai_entries(struct fy_generic_builder *gb, fy_generic doc,
				 const char **whyp)
{
	fy_generic data, item, id, entry, out;
	bool chat;

	data = fy_get(doc, "data", fy_invalid);
	if (!fy_is_sequence(data)) {
		*whyp = "the model list has no data array";
		return fy_invalid;
	}
	out = fy_seq_empty;
	fy_foreach(item, data) {
		id = fy_get(item, "id", fy_invalid);
		chat = fy_get(item, "supports_chat", true);
		entry = fy_mapping(gb, "id", id,
				   "type", chat ? "chat" : "other");
		out = fy_append(gb, out, entry);
	}
	if (!fy_is_valid(out))
		*whyp = "out of memory";
	return out;
}

const struct fyai_model_list fyai_model_list_openai = {
	.name = "openai",
	.entries = openai_entries,
};
