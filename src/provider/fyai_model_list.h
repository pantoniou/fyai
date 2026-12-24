/*
 * fyai_model_list.h - model list formats of the providers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MODEL_LIST_H
#define FYAI_MODEL_LIST_H

#include <stdbool.h>

#include "fyai.h"

/* The list describes each model: it replaces what the catalogue held. */
#define FYAI_ML_DESCRIBED	(1u << 0)
/* A model that the catalogue does not know becomes a canonical model. */
#define FYAI_ML_ADD_UNKNOWN	(1u << 1)
/* An offered model stays while listed, also when it is not a chat model. */
#define FYAI_ML_KEEP_OFFERED	(1u << 2)

/*
 * One format of a provider model list, named by the models_format of the
 * provider. entries() turns the answer into a sequence of entries in the form
 * of the OpenCode list (id, type, canonical_id, name, modalities, capabilities,
 * limit, cost), which the merge reads. It returns fy_invalid with the reason.
 */
struct fyai_model_list {
	const char *name;
	const char *key_header;		/* NULL: Authorization: Bearer */
	const char *const *headers;	/* fixed "NAME: VALUE" lines */
	unsigned int flags;
	fy_generic (*entries)(struct fy_generic_builder *gb, fy_generic doc,
			      const char **whyp);
};

extern const struct fyai_model_list fyai_model_list_opencode;
extern const struct fyai_model_list fyai_model_list_openrouter;
extern const struct fyai_model_list fyai_model_list_openai;
extern const struct fyai_model_list fyai_model_list_anthropic;
extern const struct fyai_model_list fyai_model_list_google;

/* The format @name, "opencode" for NULL or "", or NULL when unknown. */
const struct fyai_model_list *fyai_model_list_find(const char *name);

#endif
