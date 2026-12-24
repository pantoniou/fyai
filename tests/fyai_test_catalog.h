/*
 * fyai_test_catalog.h - pick catalogue models by property
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYAI_TEST_CATALOG_H
#define FYAI_TEST_CATALOG_H

#include <stdio.h>
#include <string.h>

#include "fyai_catalog.h"
#include "fyai_test.h"

/*
 * Write to @name a model of @provider in the built-in catalogue whose provider
 * id differs from its name, so that no test names a model.
 */
static inline void fyai_test_catalog_model(const char *provider, char *name,
					   size_t size)
{
	fy_generic cat, offerings, item;
	const char *id, *wire;

	cat = fyai_catalog_effective(fy_invalid, NULL);
	offerings = fy_get(fyai_catalog_provider(cat, provider), "models");
	*name = '\0';
	fy_foreach(item, offerings) {
		id = fy_get(item, "canonical_id", "");
		wire = fy_get(item, "provider_model_id", "");
		if (!*wire || !strcmp(id, wire) ||
		    fy_is_invalid(fyai_catalog_model(cat, id)))
			continue;
		snprintf(name, size, "%s", id);
		break;
	}
	FYAI_TCHECK(*name);
}

#endif
