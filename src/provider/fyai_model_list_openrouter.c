/*
 * fyai_model_list_openrouter.c - the model list of OpenRouter
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>

#include "fyai_model_list.h"

/* A price per token, as a string, to one per million tokens. */
static bool openrouter_price(fy_generic pricing, const char *key, double *out)
{
	fy_generic v = fy_get(pricing, key, fy_invalid);
	const char *s;
	char *end;
	double d;

	if (!fy_is_string(v))
		return false;
	s = fy_castp(&v, "");
	d = strtod(s, &end);
	/* A router has no price of its own and says -1. */
	if (end == s || *end || !(d >= 0 && d < 1))
		return false;
	/* Six decimals, without the noise of the product. */
	*out = (double)(long long)(d * 1e12 + 0.5) / 1e6;
	return true;
}

static fy_generic openrouter_cost(struct fy_generic_builder *gb,
				  fy_generic pricing)
{
	fy_generic input = fy_map_empty, cache = fy_map_empty;
	fy_generic text = fy_map_empty;
	double price;

	if (openrouter_price(pricing, "input_cache_read", &price))
		cache = fy_assoc(gb, cache, "read", price);
	if (openrouter_price(pricing, "input_cache_write", &price))
		cache = fy_assoc(gb, cache, "write", price);
	if (openrouter_price(pricing, "prompt", &price))
		input = fy_assoc(gb, input, "price", price);
	if (fy_len(cache))
		input = fy_assoc(gb, input, "cache", cache);
	if (fy_len(input))
		text = fy_assoc(gb, text, "input", input);
	if (openrouter_price(pricing, "completion", &price))
		text = fy_assoc(gb, text, "output",
				fy_mapping(gb, "price", price));
	return fy_mapping(gb, "text", text);
}

static bool openrouter_has(fy_generic seq, const char *text)
{
	fy_generic item;

	fy_foreach(item, seq)
		if (fy_equal(item, text))
			return true;
	return false;
}

/* The canonical id: without the alias mark and the variant. */
static const char *openrouter_canonical(struct fy_generic_builder *gb,
					const char *id)
{
	const char *out;
	char *s;

	if (*id == '~')
		id++;
	s = strndup(id, strcspn(id, ":"));
	if (!s)
		return "";
	out = fy_gb_intern_string(gb, s);
	free(s);
	return out;
}

static fy_generic openrouter_entry(struct fy_generic_builder *gb,
				   fy_generic item)
{
	fy_generic id, params, arch, caps, reasoning, limit, entry, v;
	fy_generic effort, tools, mods, pricing;
	bool chat;

	id = fy_get(item, "id", fy_invalid);
	params = fy_get(item, "supported_parameters", fy_seq_empty);
	arch = fy_get(item, "architecture", fy_invalid);
	chat = openrouter_has(params, "tools") &&
	       openrouter_has(fy_get(arch, "output_modalities", fy_seq_empty),
			      "text");
	effort = fy_get(item, "reasoning", fy_invalid);
	effort = fy_get(effort, "supported_efforts", fy_seq_empty);
	reasoning = fy_mapping(gb,
		"supported", openrouter_has(params, "reasoning"),
		"effort", effort);
	tools = fy_mapping(gb, "supported",
			   openrouter_has(params, "tools"));
	caps = fy_mapping(gb,
		"tools", tools,
		"reasoning", reasoning,
		"structured_output",
			openrouter_has(params, "structured_outputs"));
	limit = fy_map_empty;
	v = fy_get(item, "context_length", fy_invalid);
	if (fy_is_int(v))
		limit = fy_assoc(gb, limit, "context", v);
	v = fy_get(fy_get(item, "top_provider", fy_invalid),
		   "max_completion_tokens", fy_invalid);
	if (fy_is_int(v))
		limit = fy_assoc(gb, limit, "output", v);
	mods = fy_get(arch, "input_modalities", fy_seq_empty);
	mods = fy_mapping(gb, "input", mods);
	pricing = fy_get(item, "pricing", fy_invalid);
	entry = fy_mapping(gb,
		"id", id,
		"type", chat ? "chat" : "other",
		"canonical_id",
			openrouter_canonical(gb, fy_castp(&id, "")),
		"name", fy_get(item, "name", ""),
		"modalities", mods,
		"capabilities", caps,
		"reported_capabilities", params,
		"limit", limit,
		"cost", openrouter_cost(gb, pricing));
	v = fy_get(item, "is_open_weight", fy_invalid);
	if (fy_is_bool(v))
		entry = fy_assoc(gb, entry, "open_weights", v);
	return entry;
}

static fy_generic openrouter_entries(struct fy_generic_builder *gb,
				     fy_generic doc, const char **whyp)
{
	fy_generic data, item, out;

	data = fy_get(doc, "data", fy_invalid);
	if (!fy_is_sequence(data)) {
		*whyp = "the model list has no data array";
		return fy_invalid;
	}
	out = fy_seq_empty;
	fy_foreach(item, data)
		out = fy_append(gb, out, openrouter_entry(gb, item));
	if (!fy_is_valid(out))
		*whyp = "out of memory";
	return out;
}

const struct fyai_model_list fyai_model_list_openrouter = {
	.name = "openrouter",
	.flags = FYAI_ML_DESCRIBED | FYAI_ML_ADD_UNKNOWN |
		 FYAI_ML_KEEP_OFFERED,
	.entries = openrouter_entries,
};
