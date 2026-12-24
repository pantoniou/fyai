/*
 * fyai_model_list.c - the registry of model list formats
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stddef.h>
#include <string.h>

#include "fyai_model_list.h"

const struct fyai_model_list *fyai_model_list_find(const char *name)
{
	static const struct fyai_model_list *const lists[] = {
		&fyai_model_list_opencode,
		&fyai_model_list_openrouter,
		&fyai_model_list_openai,
		&fyai_model_list_anthropic,
		&fyai_model_list_google,
	};
	size_t i;

	if (!name || !*name)
		return &fyai_model_list_opencode;
	for (i = 0; i < sizeof(lists) / sizeof(lists[0]); i++)
		if (!strcmp(lists[i]->name, name))
			return lists[i];
	return NULL;
}
