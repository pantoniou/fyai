/*
 * fyai_schema_ref.h - the schema resources of one validation
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYAI_SCHEMA_REF_H
#define FYAI_SCHEMA_REF_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct schema_resource;

/* The resources and anchors that the schemas of a validation declare. */
struct schema_registry {
	struct schema_resource *entry;
	size_t count, size;
	char **uri;		/* each URI once */
	size_t nuri, uri_size;
};

/*
 * Resolve the reference @ref against @base, as RFC 3986 section 5 does. The
 * result belongs to @reg. Returns NULL when memory runs out.
 */
const char *schema_uri_resolve(struct schema_registry *reg, const char *base,
			       const char *ref);

/* The same without the fragment: the URI of a resource. */
const char *schema_uri_resource(struct schema_registry *reg, const char *base,
				const char *ref);

/*
 * Register @schema as the resource @uri (@anchor is NULL), or as the anchor
 * @anchor of that resource. The first registration of a name stays.
 */
int schema_registry_add(struct schema_registry *reg, const char *uri,
			const char *anchor, bool dynamic, fy_generic schema);

/*
 * The resource (@anchor is NULL) or the anchor of it, or fy_invalid. With
 * @dynamic, only a $dynamicAnchor matches.
 */
fy_generic schema_registry_find(const struct schema_registry *reg,
				const char *uri, const char *anchor,
				bool dynamic);

/* Whether one of the registrations @first to @end - 1 is of @uri. */
bool schema_registry_declares(const struct schema_registry *reg, size_t first,
			      size_t end, const char *uri);

/*
 * Find the target of the reference @ref in a schema with the base URI @base.
 * @urip is the base URI of the resource that holds the target, and @anchorp
 * the plain name of the fragment, or NULL. Returns fy_invalid when the
 * reference does not resolve.
 */
fy_generic schema_registry_resolve(struct schema_registry *reg,
				   const char *base, const char *ref,
				   const char **urip, const char **anchorp);

void schema_registry_cleanup(struct schema_registry *reg);

#endif
