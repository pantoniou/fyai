/*
 * fyai_model_list_opencode.c - the model list of OpenCode
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_model_list.h"

static fy_generic opencode_entries(struct fy_generic_builder *gb,
				   fy_generic doc, const char **whyp)
{
	fy_generic data = fy_get(doc, "data", fy_invalid);

	(void)gb;
	if (!fy_is_sequence(data)) {
		*whyp = "the model list has no data array";
		return fy_invalid;
	}
	return data;
}

const struct fyai_model_list fyai_model_list_opencode = {
	.name = "opencode",
	.flags = FYAI_ML_DESCRIBED | FYAI_ML_ADD_UNKNOWN,
	.entries = opencode_entries,
};
