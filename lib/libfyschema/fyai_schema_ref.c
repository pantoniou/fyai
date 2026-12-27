/*
 * fyai_schema_ref.c - URIs, resources and anchors of JSON Schemas
 *
 * Nothing here reads a file or the network: a reference resolves to a schema
 * that the caller gave, or does not resolve.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_schema_ref.h"

struct schema_resource {
	const char *uri;	/* owned by the registry */
	char *anchor;
	bool dynamic;
	fy_generic schema;
};

/* The length of "scheme:" at the start of @s, or 0. */
static size_t uri_scheme_len(const char *s)
{
	size_t i;

	if (!isalpha((unsigned char)*s))
		return 0;
	for (i = 1; s[i]; i++) {
		if (s[i] == ':')
			return i + 1;
		if (!isalnum((unsigned char)s[i]) && !strchr("+-.", s[i]))
			break;
	}
	return 0;
}

/* The length of "scheme:" and "//authority" at the start of @s. */
static size_t uri_prefix_len(const char *s)
{
	size_t n = uri_scheme_len(s);

	if (s[n] == '/' && s[n + 1] == '/')
		n += 2 + strcspn(s + n + 2, "/?#");
	return n;
}

/* Remove the "." and ".." segments of the absolute path @path, in place. */
static void uri_remove_dots(char *path, size_t len)
{
	char *in = path, *end = path + len, *out = path;
	size_t n;

	while (in < end) {
		/* @in is at the '/' that starts a segment */
		n = 1;
		while (in + n < end && in[n] != '/')
			n++;
		if (n == 2 && in[1] == '.') {
			if (in + n == end)
				*out++ = '/';
		} else if (n == 3 && in[1] == '.' && in[2] == '.') {
			while (out > path && *--out != '/')
				;
			if (in + n == end)
				*out++ = '/';
		} else {
			memmove(out, in, n);
			out += n;
		}
		in += n;
	}
	/* the query and the fragment follow the path */
	memmove(out, end, strlen(end) + 1);
}

static const char *uri_intern(struct schema_registry *reg, char *uri)
{
	char **p;
	size_t i, size;

	for (i = 0; i < reg->nuri; i++) {
		if (!strcmp(reg->uri[i], uri)) {
			free(uri);
			return reg->uri[i];
		}
	}
	if (reg->nuri == reg->uri_size) {
		size = reg->uri_size ? reg->uri_size * 2 : 8;
		p = realloc(reg->uri, size * sizeof(*p));
		if (!p) {
			free(uri);
			return NULL;
		}
		reg->uri = p;
		reg->uri_size = size;
	}
	reg->uri[reg->nuri++] = uri;
	return uri;
}

const char *schema_uri_resolve(struct schema_registry *reg, const char *base,
			       const char *ref)
{
	size_t blen, rlen = strlen(ref), keep, prefix, path;
	const char *p;
	char *out;

	blen = strlen(base);
	out = malloc(blen + rlen + 2);
	if (!out)
		return NULL;

	prefix = uri_prefix_len(base);
	if (uri_scheme_len(ref)) {
		keep = 0;
	} else if (!*ref || *ref == '#') {
		keep = strcspn(base, "#");
	} else if (*ref == '?') {
		keep = strcspn(base, "?#");
	} else if (ref[0] == '/' && ref[1] == '/') {
		keep = uri_scheme_len(base);
	} else if (*ref == '/') {
		keep = prefix;
	} else {
		/* up to and with the last '/' of the path of the base */
		keep = prefix;
		for (p = base + prefix; *p && !strchr("?#", *p); p++)
			if (*p == '/')
				keep = p + 1 - base;
	}
	memcpy(out, base, keep);
	/* an authority with an empty path takes a "/" before a relative one */
	if (keep && keep == prefix && !strchr("/?#", *ref) && *ref &&
	    keep > uri_scheme_len(base))
		out[keep++] = '/';
	memcpy(out + keep, ref, rlen + 1);

	path = uri_prefix_len(out);
	if (out[path] == '/')
		uri_remove_dots(out + path, strcspn(out + path, "?#"));
	return uri_intern(reg, out);
}

const char *schema_uri_resource(struct schema_registry *reg, const char *base,
				const char *ref)
{
	const char *full = schema_uri_resolve(reg, base, ref);
	char *copy;

	if (!full || !strchr(full, '#'))
		return full;
	copy = strndup(full, strcspn(full, "#"));
	return copy ? uri_intern(reg, copy) : NULL;
}

static const struct schema_resource *
registry_lookup(const struct schema_registry *reg, const char *uri,
		const char *anchor)
{
	const struct schema_resource *r;
	size_t i;

	for (i = 0; i < reg->count; i++) {
		r = &reg->entry[i];
		if (!strcmp(r->uri, uri) && !r->anchor == !anchor &&
		    (!anchor || !strcmp(r->anchor, anchor)))
			return r;
	}
	return NULL;
}

int schema_registry_add(struct schema_registry *reg, const char *uri,
			const char *anchor, bool dynamic, fy_generic schema)
{
	struct schema_resource *p;
	char *copy = NULL;
	size_t size;

	if (registry_lookup(reg, uri, anchor))
		return 0;
	if (reg->count == reg->size) {
		size = reg->size ? reg->size * 2 : 8;
		p = realloc(reg->entry, size * sizeof(*p));
		if (!p)
			return -1;
		reg->entry = p;
		reg->size = size;
	}
	if (anchor) {
		copy = strdup(anchor);
		if (!copy)
			return -1;
	}
	reg->entry[reg->count++] = (struct schema_resource){
		.uri = uri,
		.anchor = copy,
		.dynamic = dynamic,
		.schema = schema,
	};
	return 0;
}

fy_generic schema_registry_find(const struct schema_registry *reg,
				const char *uri, const char *anchor,
				bool dynamic)
{
	const struct schema_resource *r;

	r = registry_lookup(reg, uri, anchor);
	if (!r || (dynamic && !r->dynamic))
		return fy_invalid;
	return r->schema;
}

bool schema_registry_declares(const struct schema_registry *reg, size_t first,
			      size_t end, const char *uri)
{
	size_t i;

	for (i = first; i < end && i < reg->count; i++) {
		if (!strcmp(reg->entry[i].uri, uri))
			return true;
	}
	return false;
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = tolower((unsigned char)c);
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Undo the percent encoding of a fragment, in place. */
static void uri_percent_decode(char *s)
{
	char *out = s;
	int hi, lo;

	for (; *s; s++) {
		if (*s == '%' && (hi = hex_digit(s[1])) >= 0 &&
		    (lo = hex_digit(s[2])) >= 0 && (hi || lo)) {
			*out++ = hi << 4 | lo;
			s += 2;
		} else
			*out++ = *s;
	}
	*out = '\0';
}

/* One token of a JSON pointer: the member or the item of @v. */
static fy_generic pointer_step(fy_generic v, const char *token)
{
	const char *p;
	size_t index = 0;

	if (fy_is_mapping(v))
		return fy_get(v, token);
	if (!fy_is_sequence(v) || !*token || (token[0] == '0' && token[1]))
		return fy_invalid;
	for (p = token; *p; p++) {
		if (*p < '0' || *p > '9' ||
		    index > (SIZE_MAX - (*p - '0')) / 10)
			return fy_invalid;
		index = index * 10 + (*p - '0');
	}
	return fy_get_at(v, index);
}

/*
 * Follow the JSON pointer @p, which starts with '/', and is consumed. A "$id"
 * on the way moves @urip to the resource that holds the target.
 */
static fy_generic pointer_resolve(struct schema_registry *reg, fy_generic v,
				  char *p, const char **urip)
{
	char *token, *in, *out, *next;
	fy_generic id;

	for (; p && fy_is_valid(v); p = next) {
		token = p + 1;
		next = strchr(token, '/');
		if (next)
			*next = '\0';
		for (in = out = token; *in; in++, out++) {
			if (*in != '~') {
				*out = *in;
				continue;
			}
			in++;
			if (*in != '0' && *in != '1')
				return fy_invalid;
			*out = *in == '0' ? '~' : '/';
		}
		*out = '\0';

		v = pointer_step(v, token);
		id = fy_is_mapping(v) ? fy_get(v, "$id") : fy_invalid;
		if (fy_is_string(id)) {
			*urip = schema_uri_resource(reg, *urip,
						    fy_castp(&id, ""));
			if (!*urip)
				return fy_invalid;
		}
		if (next)
			*next = '/';
	}
	return v;
}

fy_generic schema_registry_resolve(struct schema_registry *reg,
				   const char *base, const char *ref,
				   const char **urip, const char **anchorp)
{
	const char *full, *uri, *frag;
	fy_generic target;
	char *copy;

	*anchorp = NULL;
	full = schema_uri_resolve(reg, base, ref);
	uri = full ? schema_uri_resource(reg, base, ref) : NULL;
	if (!uri)
		return fy_invalid;
	frag = strchr(full, '#');
	copy = strdup(frag ? frag + 1 : "");
	if (!copy)
		return fy_invalid;
	uri_percent_decode(copy);
	*urip = uri;

	target = schema_registry_find(reg, uri,
				      *copy && *copy != '/' ? copy : NULL,
				      false);
	if (*copy == '/' && fy_is_valid(target)) {
		target = pointer_resolve(reg, target, copy, urip);
	} else if (*copy && *copy != '/' && fy_is_valid(target)) {
		*anchorp = uri_intern(reg, copy);
		return *anchorp ? target : fy_invalid;
	}
	free(copy);
	return target;
}

void schema_registry_cleanup(struct schema_registry *reg)
{
	size_t i;

	for (i = 0; i < reg->count; i++)
		free(reg->entry[i].anchor);
	for (i = 0; i < reg->nuri; i++)
		free(reg->uri[i]);
	free(reg->entry);
	free(reg->uri);
	*reg = (struct schema_registry){};
}
