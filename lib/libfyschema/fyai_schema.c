/*
 * fyai_schema.c - rudimentary JSON Schema (draft 2020-12 subset) validator
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * Uses libfyaml generics as the data model, following the report convention
 * of fyai_config_validate_report: returns a mapping { result, problems }.
 * Good enough for parsing/validating tool schemas from the provider catalogue.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <float.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <regex.h>

#include "fyai_schema.h"
#include "fyai_schema_ref.h"
#include "fyai_utf8.h"

/*
 * Append a problem string to @problems. @fmt is a printf-style format that
 * should include the path prefix. Mirrors config_problem_add.
 */
static fy_generic schema_problem_add(struct fy_generic_builder *gb,
				     fy_generic problems,
				     const char *fmt, ...)
{
	va_list ap;
	char *msg = NULL;
	fy_generic out;

	va_start(ap, fmt);
	if (vasprintf(&msg, fmt, ap) < 0)
		msg = NULL;
	va_end(ap);
	if (!msg)
		return problems;
	out = fy_append(gb, problems, msg);
	free(msg);
	return out;
}

static bool schema_problem_any(fy_generic problems)
{
	fy_generic p;

	fy_foreach(p, problems)
		return true;
	return false;
}

/*
 * Build a child path: "<parent>/<segment>". Segment may be a property name
 * or an array index (rendered as a string). Returns a malloc'd string.
 */
static char *schema_path_join(const char *parent, const char *segment)
{
	char *out;
	int n;

	if (!parent || !*parent)
		return strdup(segment);
	n = asprintf(&out, "%s/%s", parent, segment);
	return n < 0 ? NULL : out;
}

static char *schema_path_index(const char *parent, size_t idx)
{
	char *out;
	int n;

	if (!parent || !*parent)
		n = asprintf(&out, "%zu", idx);
	else
		n = asprintf(&out, "%s/%zu", parent, idx);
	return n < 0 ? NULL : out;
}

/*
 * Check whether @instance matches a single JSON Schema type name.
 * Non-standard types (custom, web_search, image_generation, etc.) accept
 * anything — they are opaque pass-through schemas.
 */
static bool schema_type_matches(fy_generic type_name, fy_generic instance)
{
	if (!fy_is_valid(type_name))
		return true;

	if (fy_equal(type_name, "object"))
		return fy_is_mapping(instance);
	if (fy_equal(type_name, "array"))
		return fy_is_sequence(instance);
	if (fy_equal(type_name, "string"))
		return fy_is_string(instance);
	if (fy_equal(type_name, "integer")) {
		if (fy_is_int(instance))
			return true;
		/* Accept a float with zero fractional part. */
		if (fy_is_float(instance)) {
			double d = fy_cast(instance, 0.0);
			return isfinite(d) && trunc(d) == d;
		}
		return false;
	}
	if (fy_equal(type_name, "number"))
		return fy_is_int(instance) ||
		       fy_is_float(instance);
	if (fy_equal(type_name, "boolean"))
		return fy_generic_is_bool(instance);
	if (fy_equal(type_name, "null"))
		return fy_is_null(instance);

	/* Non-standard type: accept anything. */
	return true;
}

/*
 * Check the "type" keyword. @type may be a string or an array of strings.
 * Returns true if the instance matches any of the named types.
 */
static bool schema_check_type(fy_generic type, fy_generic instance)
{
	fy_generic t;

	/* Array of types: try each. */
	if (fy_is_sequence(type)) {
		fy_foreach(t, type) {
			if (schema_type_matches(t, instance))
				return true;
		}
		return false;
	}

	/* Single string type. */
	if (fy_is_string(type))
		return schema_type_matches(type, instance);

	/* Unknown shape: accept. */
	return true;
}

/* ---- numeric helpers (JSON numbers arrive as int or float generics) ---- */

static double schema_to_double(fy_generic v)
{
	if (fy_is_int(v))
		return (double)fy_cast(v, 0LL);
	if (fy_is_float(v))
		return fy_cast(v, 0.0);
	return 0.0;
}

static bool schema_is_numeric(fy_generic v)
{
	return fy_is_int(v) || fy_is_float(v);
}

static bool schema_values_equal(fy_generic a, fy_generic b)
{
	fy_generic key, av, bv;
	long double da, db;
	size_t i, n;

	if (fy_is_int(a) && fy_is_int(b))
		return fy_cast(a, 0LL) == fy_cast(b, 0LL);
	if (schema_is_numeric(a) && schema_is_numeric(b)) {
		da = fy_is_int(a) ? (long double)fy_cast(a, 0LL) :
			(long double)fy_cast(a, 0.0);
		db = fy_is_int(b) ? (long double)fy_cast(b, 0LL) :
			(long double)fy_cast(b, 0.0);
		return da == db;
	}
	if (fy_is_sequence(a) && fy_is_sequence(b)) {
		n = fy_len(a);
		if (n != fy_len(b))
			return false;
		for (i = 0; i < n; i++) {
			if (!schema_values_equal(fy_get_at(a, i), fy_get_at(b, i)))
				return false;
		}
		return true;
	}
	if (fy_is_mapping(a) && fy_is_mapping(b)) {
		n = fy_generic_mapping_get_pair_count(a);
		if (n != fy_generic_mapping_get_pair_count(b))
			return false;
		fy_foreach(key, a) {
			av = fy_get(a, key);
			bv = fy_get(b, key);
			if (fy_is_invalid(bv) ||
			    !schema_values_equal(av, bv))
				return false;
		}
		return true;
	}
	return fy_equal(a, b);
}

/* The order of two numbers; integers compare exactly. */
static int schema_compare(fy_generic a, fy_generic b)
{
	long long ia, ib;
	double da, db;

	if (fy_is_int(a) && fy_is_int(b)) {
		ia = fy_cast(a, 0LL);
		ib = fy_cast(b, 0LL);
		return (ia > ib) - (ia < ib);
	}
	da = schema_to_double(a);
	db = schema_to_double(b);
	return (da > db) - (da < db);
}

/*
 * The magnitude of a number as @digits * 10^@exp, from the shortest decimal
 * form that reads back as the same value: what the JSON text most likely said.
 */
static bool schema_decimal(fy_generic v, unsigned long long *digits, int *exp)
{
	const char *p;
	char buf[40];
	long long i;
	double d;
	int prec;

	if (fy_is_int(v)) {
		i = fy_cast(v, 0LL);
		*digits = i < 0 ? -(unsigned long long)i : (unsigned long long)i;
		*exp = 0;
		return true;
	}
	d = fabs(schema_to_double(v));
	if (!isfinite(d))
		return false;
	for (prec = 0; prec < 16; prec++) {
		snprintf(buf, sizeof(buf), "%.*e", prec, d);
		if (strtod(buf, NULL) == d)
			break;
	}
	snprintf(buf, sizeof(buf), "%.*e", prec, d);
	/* skip the radix character, whatever the locale makes it */
	*digits = 0;
	for (p = buf; *p && *p != 'e'; p++)
		if (*p >= '0' && *p <= '9')
			*digits = *digits * 10 + (*p - '0');
	*exp = atoi(p + 1) - prec;
	return true;
}

/* Exact in decimal: 0.0075 is a multiple of 0.0001, and 1e-20 is not of 1. */
static bool schema_is_multiple_of(fy_generic instance, fy_generic divisor)
{
	unsigned long long n, m, r, t;
	int ne, me, i, j;

	if (!schema_is_numeric(instance) || !schema_is_numeric(divisor))
		return true;
	if (schema_to_double(divisor) <= 0.0 ||
	    !schema_decimal(instance, &n, &ne) ||
	    !schema_decimal(divisor, &m, &me) || !m)
		return false;
	if (!n)
		return true;

	if (ne < me) {
		/* the divisor, scaled up to the unit of the instance */
		for (i = ne; i < me; i++) {
			if (m > n / 10)
				return false;
			m *= 10;
		}
		return n % m == 0;
	}
	/* n * 10^(ne - me) modulo m, by additions that cannot overflow */
	r = n % m;
	for (i = me; i < ne && r; i++) {
		for (t = 0, j = 0; j < 10; j++)
			t = (t + r) % m;
		r = t;
	}
	return !r;
}

/* A count: a number with no fraction, also when written as 2.0 */
static bool schema_nonnegative_size(fy_generic v, size_t *sizep)
{
	long long value;
	double d;

	if (fy_is_int(v)) {
		value = fy_cast(v, 0LL);
	} else if (fy_is_float(v)) {
		d = fy_cast(v, 0.0);
		if (!(d >= 0.0 && d < 9223372036854775808.0) || trunc(d) != d)
			return false;
		value = (long long)d;
	} else
		return false;
	if (value < 0 || (unsigned long long)value > SIZE_MAX)
		return false;
	*sizep = (size_t)value;
	return true;
}

/*
 * Best-effort "uri" format check: an ASCII letter followed by zero or more
 * ASCII alphanumeric/+-. characters and ':'. Other formats are accepted.
 */
static bool schema_check_uri(const char *s)
{
	size_t i;

	if (!*s)
		return false;
	for (i = 0; s[i]; i++) {
		if (s[i] == ':')
			return i > 0;
		if (i == 0 && !((s[i] >= 'A' && s[i] <= 'Z') ||
				  (s[i] >= 'a' && s[i] <= 'z')))
			return false;
		if (i > 0 && !((s[i] >= 'A' && s[i] <= 'Z') ||
			       (s[i] >= 'a' && s[i] <= 'z') ||
			       (s[i] >= '0' && s[i] <= '9') ||
			       s[i] == '+' || s[i] == '-' || s[i] == '.'))
			return false;
	}
	return false;
}

static bool schema_check_format(fy_generic fmt, fy_generic instance)
{
	const char *s;

	if (!fy_is_valid(fmt) || fy_equal(fmt, "uri")) {
		s = fy_castp(&instance, "");
		return schema_check_uri(s);
	}
	/* Unknown format: accept (we only promised uri). */
	return true;
}

/*
 * Schema patterns are ECMAScript regexes, but regcomp() takes POSIX ERE and
 * each C library reads the other escapes in its own way. Translate the escapes
 * that have an ERE form and refuse the rest, so all platforms agree.
 */
static int schema_regcomp(regex_t *re, const char *pattern)
{
	static const char ctrl_in[] = "tnrfv", ctrl_out[] = "\t\n\r\f\v";
	const char *p, *rep, *ctrl;
	bool bracket = false, dash = false;
	char *ere, *o;
	int rc;

	/* The longest translation of two bytes is "[^[:space:]]" */
	ere = malloc(6 * strlen(pattern) + 8);
	if (!ere)
		return REG_ESPACE;

	for (p = pattern, o = ere; *p; p++) {
		if (bracket) {
			/* copy [:class:] and friends whole */
			if (*p == '[' && p[1] && strchr(":.=", p[1])) {
				const char end[] = { p[1], ']', '\0' };
				const char *e = strstr(p + 2, end);

				if (e) {
					memcpy(o, p, e + 2 - p);
					o += e + 2 - p;
					p = e + 1;
					continue;
				}
			}
			if (*p == ']') {
				if (dash)
					*o++ = '-';
				*o++ = ']';
				bracket = dash = false;
				continue;
			}
		} else if (*p == '[') {
			bracket = true;
			*o++ = *p;
			if (p[1] == '^')
				*o++ = *++p;
			/* a leading ']' is a member */
			if (p[1] == ']')
				*o++ = *++p;
			continue;
		}
		if (*p != '\\') {
			*o++ = *p;
			continue;
		}

		if (!*++p)
			goto refuse;
		ctrl = strchr(ctrl_in, *p);
		if (ctrl) {
			*o++ = ctrl_out[ctrl - ctrl_in];
			continue;
		}
		switch (*p) {
		case 'd':
			rep = bracket ? "0-9" : "[0-9]";
			break;
		case 'w':
			rep = bracket ? "A-Za-z0-9_" : "[A-Za-z0-9_]";
			break;
		case 's':
			rep = bracket ? "[:space:]" : "[[:space:]]";
			break;
		case 'D':
			rep = bracket ? NULL : "[^0-9]";
			break;
		case 'W':
			rep = bracket ? NULL : "[^A-Za-z0-9_]";
			break;
		case 'S':
			rep = bracket ? NULL : "[^[:space:]]";
			break;
		default:
			/* \b, \p, \u, back references and the like */
			if (isalnum((unsigned char)*p))
				goto refuse;
			if (bracket) {
				if (strchr("[]^", *p))
					goto refuse;
				if (*p == '-')
					dash = true;
				else
					*o++ = *p;
			} else {
				if (strchr(".[]()*+?{}|^$\\", *p))
					*o++ = '\\';
				*o++ = *p;
			}
			continue;
		}
		if (!rep)
			goto refuse;
		o = stpcpy(o, rep);
	}
	*o = '\0';

	/* an empty pattern matches all strings, but not every regcomp takes it */
	rc = regcomp(re, *ere ? ere : ".*", REG_EXTENDED | REG_NOSUB);
	free(ere);
	return rc;

refuse:
	free(ere);
	return REG_BADPAT;
}

static int schema_regex_matches(const char *pattern, const char *value)
{
	regex_t re;
	int rc;

	rc = schema_regcomp(&re, pattern);
	if (rc)
		return -1;
	rc = regexec(&re, value, 0, NULL, 0);
	regfree(&re);
	return rc == 0;
}

static fy_generic schema_reject_unsupported(struct fy_generic_builder *gb,
						    fy_generic schema, const char *path,
						    fy_generic problems)
{
	static const char * const keywords[] = {
		"$vocabulary",
		/* Pre-2020-12 spellings whose semantics are not implemented. */
		"definitions", "additionalItems",
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(keywords); i++) {
		if (fy_is_invalid(fy_get(schema, keywords[i])))
			continue;
		problems = schema_problem_add(gb, problems,
			"%s: unsupported JSON Schema keyword '%s'",
			path[0] ? path : "<root>", keywords[i]);
	}
	return problems;
}

/*
 * A resource that validation is in. The chain up is the dynamic scope that
 * "$dynamicRef" searches.
 */
struct schema_scope {
	const struct schema_scope *up;
	struct schema_registry *reg;
	const char *base;
	fy_generic entered;	/* the schema that @base already counts */
};

/* The first walk of the schemas: what they declare and what they refer to. */
struct schema_walk {
	struct schema_registry *reg;
	fy_generic refs;	/* sequence of {base, ref, path} */
};

/* Register what @schema declares; @basep moves to its "$id". */
static int schema_walk_declare(struct schema_walk *walk, fy_generic schema,
			       const char **basep)
{
	static const char * const anchors[] = { "$dynamicAnchor", "$anchor" };
	fy_generic v;
	size_t i;

	v = fy_get(schema, "$id");
	if (fy_is_string(v)) {
		*basep = schema_uri_resource(walk->reg, *basep,
					     fy_castp(&v, ""));
		if (!*basep || schema_registry_add(walk->reg, *basep, NULL,
						   false, schema))
			return -1;
	}
	for (i = 0; i < ARRAY_SIZE(anchors); i++) {
		v = fy_get(schema, anchors[i]);
		if (fy_is_string(v) &&
		    schema_registry_add(walk->reg, *basep, fy_castp(&v, ""),
					!i, schema))
			return -1;
	}
	return 0;
}

static fy_generic schema_walk_refs(struct fy_generic_builder *gb,
				   struct schema_walk *walk, fy_generic schema,
				   const char *base, const char *path,
				   fy_generic problems)
{
	static const char * const refs[] = { "$ref", "$dynamicRef" };
	fy_generic v;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(refs); i++) {
		v = fy_get(schema, refs[i]);
		if (fy_is_string(v))
			walk->refs = fy_append(gb, walk->refs,
				fy_mapping(gb, "base", base, "ref", v,
					   "path", path));
	}
	return problems;
}

/*
 * A schema of the caller. What is wrong with it counts only when a reference
 * reaches one of the resources that it declares.
 */
struct schema_document {
	size_t first, end;	/* its entries in the registry */
	fy_generic problems, refs;
	bool used;
};

/* A reference must resolve even where no instance reaches it. */
static fy_generic schema_check_refs(struct fy_generic_builder *gb,
				    struct schema_walk *walk,
				    struct schema_document *doc, size_t ndoc,
				    fy_generic problems)
{
	const char *ref, *uri, *anchor;
	fy_generic r, base, v, more;
	size_t i, j;

	/* the refs of each document that is reached join the list */
	for (i = 0; i < fy_len(walk->refs); i++) {
		r = fy_get_at(walk->refs, i);
		base = fy_get(r, "base");
		v = fy_get(r, "ref");
		ref = fy_castp(&v, "");
		if (fy_is_invalid(schema_registry_resolve(walk->reg,
				fy_castp(&base, ""), ref, &uri, &anchor))) {
			problems = schema_problem_add(gb, problems,
				"%s: unresolved %s$ref '%s'",
				fy_get(r, "path", ""),
				*ref == '#' ? "local " : "", ref);
			continue;
		}
		for (j = 0; j < ndoc; j++) {
			if (doc[j].used ||
			    !schema_registry_declares(walk->reg, doc[j].first,
						      doc[j].end, uri))
				continue;
			doc[j].used = true;
			fy_foreach(more, doc[j].problems)
				problems = fy_append(gb, problems, more);
			fy_foreach(more, doc[j].refs)
				walk->refs = fy_append(gb, walk->refs, more);
		}
	}
	return problems;
}

static fy_generic schema_check_supported(struct fy_generic_builder *gb,
					 struct schema_walk *walk,
					 const char *base,
					 fy_generic schema, const char *path,
					 fy_generic problems,
					 unsigned int depth)
{
	static const char * const direct[] = {
		"additionalProperties", "propertyNames", "items", "contains",
		"not", "if", "then", "else", "unevaluatedProperties",
		"unevaluatedItems",
	};
	static const char * const schema_maps[] = {
		"properties", "patternProperties", "dependentSchemas", "$defs",
		"dependencies",
	};
	static const char * const schema_sequences[] = {
		"prefixItems", "allOf", "anyOf", "oneOf",
	};
	fy_generic child, collection, key, elem;
	char *cpath, *epath;
	size_t i, j;

	if (fy_generic_is_bool(schema) || fy_is_invalid(schema))
		return problems;
	if (!fy_is_mapping(schema))
		return schema_problem_add(gb, problems,
			"%s: schema must be a mapping or boolean", path);
	if (depth > 128)
		return schema_problem_add(gb, problems,
			"%s: schema recursion limit exceeded", path);

	problems = schema_reject_unsupported(gb, schema, path, problems);
	if (schema_walk_declare(walk, schema, &base))
		return schema_problem_add(gb, problems,
			"%s: unable to register the schema", path);
	problems = schema_walk_refs(gb, walk, schema, base, path, problems);

	for (i = 0; i < ARRAY_SIZE(direct); i++) {
		child = fy_get(schema, direct[i]);
		if (fy_is_invalid(child))
			continue;
		cpath = schema_path_join(path, direct[i]);
		if (!cpath)
			continue;
		problems = schema_check_supported(gb, walk, base, child, cpath, problems,
						  depth + 1);
		free(cpath);
	}
	for (i = 0; i < ARRAY_SIZE(schema_maps); i++) {
		collection = fy_get(schema, schema_maps[i]);
		if (!fy_is_mapping(collection))
			continue;
		fy_foreach(key, collection) {
			/* "dependencies" also holds lists of names */
			if (!strcmp(schema_maps[i], "dependencies") &&
			    fy_is_sequence(fy_get(collection, key)))
				continue;
			cpath = schema_path_join(path, schema_maps[i]);
			if (!cpath)
				continue;
			epath = schema_path_join(cpath, fy_castp(&key, ""));
			free(cpath);
			if (!epath)
				continue;
			problems = schema_check_supported(gb, walk, base,
				fy_get(collection, key), epath, problems, depth + 1);
			free(epath);
		}
	}
	for (i = 0; i < ARRAY_SIZE(schema_sequences); i++) {
		collection = fy_get(schema, schema_sequences[i]);
		if (!fy_is_sequence(collection))
			continue;
		fy_foreach_idx_item(j, elem, collection) {
			cpath = schema_path_join(path, schema_sequences[i]);
			if (!cpath)
				continue;
			epath = schema_path_index(cpath, j);
			free(cpath);
			if (!epath)
				continue;
			problems = schema_check_supported(gb, walk, base, elem, epath,
							  problems, depth + 1);
			free(epath);
		}
	}
	return problems;
}

/*
 * Validate @instance against @schema, accumulating problems into @problems.
 * @path is the JSON-pointer-ish path to the instance node ("" for root).
 * Returns the (possibly extended) problems sequence.
 */
static fy_generic schema_validate(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen);

static fy_generic schema_validate_const_enum(struct fy_generic_builder *gb,
						      fy_generic schema,
						      fy_generic instance,
						      const char *path,
						      fy_generic problems)
{
	fy_generic v, sub;
	bool found;

	v = fy_get(schema, "const");
	if (fy_is_valid(v) && !schema_values_equal(v, instance))
		problems = schema_problem_add(gb, problems,
			"%s: does not match const", path[0] ? path : "<root>");

	v = fy_get(schema, "enum");
	if (fy_is_valid(v) && fy_is_sequence(v)) {
		found = false;
		/* The same equality as const: 1 and 1.0 match at any depth. */
		fy_foreach(sub, v) {
			if (schema_values_equal(sub, instance)) {
				found = true;
				break;
			}
		}
		if (!found)
			problems = schema_problem_add(gb, problems,
				"%s: not in enum", path[0] ? path : "<root>");
	}
	return problems;
}

static fy_generic schema_validate_string(struct fy_generic_builder *gb,
					 fy_generic schema, fy_generic instance,
					 const char *path, fy_generic problems)
{
	fy_generic v;
	const char *s, *pat;
	regex_t re;
	size_t len, limit;
	int rc;

	s = fy_castp(&instance, "");
	len = fyai_utf8_length(s);
	v = fy_get(schema, "minLength");
	if (schema_nonnegative_size(v, &limit) && len < limit)
		problems = schema_problem_add(gb, problems,
			"%s: string length %zu < minLength %zu",
			path[0] ? path : "<root>", len,
			limit);

	v = fy_get(schema, "maxLength");
	if (schema_nonnegative_size(v, &limit) && len > limit)
		problems = schema_problem_add(gb, problems,
			"%s: string length %zu > maxLength %zu",
			path[0] ? path : "<root>", len,
			limit);

	v = fy_get(schema, "pattern");
	if (fy_is_string(v)) {
		pat = fy_castp(&v, "");
		rc = schema_regcomp(&re, pat);
		if (rc) {
			problems = schema_problem_add(gb, problems,
				"%s: invalid pattern '%s'",
				path[0] ? path : "<root>", pat);
		} else {
			rc = regexec(&re, s, 0, NULL, 0);
			regfree(&re);
			if (rc == REG_NOMATCH)
				problems = schema_problem_add(gb, problems,
					"%s: does not match pattern '%s'",
					path[0] ? path : "<root>", pat);
		}
	}

	v = fy_get(schema, "format");
	if (fy_is_string(v) && !schema_check_format(v, instance))
		problems = schema_problem_add(gb, problems,
			"%s: invalid format '%s'", path[0] ? path : "<root>",
			fy_castp(&v, ""));
	return problems;
}

static fy_generic schema_validate_numeric(struct fy_generic_builder *gb,
					  fy_generic schema, fy_generic instance,
					  const char *path, fy_generic problems)
{
	fy_generic v;
	double d;

	d = schema_to_double(instance);
	v = fy_get(schema, "minimum");
	if (schema_is_numeric(v) && schema_compare(instance, v) < 0)
		problems = schema_problem_add(gb, problems,
			"%s: %g < minimum %g", path[0] ? path : "<root>", d,
			schema_to_double(v));

	v = fy_get(schema, "maximum");
	if (schema_is_numeric(v) && schema_compare(instance, v) > 0)
		problems = schema_problem_add(gb, problems,
			"%s: %g > maximum %g", path[0] ? path : "<root>", d,
			schema_to_double(v));

	v = fy_get(schema, "exclusiveMinimum");
	if (schema_is_numeric(v) && schema_compare(instance, v) <= 0)
		problems = schema_problem_add(gb, problems,
			"%s: %g <= exclusiveMinimum %g",
			path[0] ? path : "<root>", d, schema_to_double(v));

	v = fy_get(schema, "exclusiveMaximum");
	if (schema_is_numeric(v) && schema_compare(instance, v) >= 0)
		problems = schema_problem_add(gb, problems,
			"%s: %g >= exclusiveMaximum %g",
			path[0] ? path : "<root>", d, schema_to_double(v));

	v = fy_get(schema, "multipleOf");
	if (schema_is_numeric(v) && !schema_is_multiple_of(instance, v))
		problems = schema_problem_add(gb, problems,
			"%s: %g is not a multiple of %g", path[0] ? path : "<root>",
			d, schema_to_double(v));
	return problems;
}

static fy_generic schema_validate_required(struct fy_generic_builder *gb,
					    fy_generic schema, fy_generic instance,
					    const char *path, fy_generic problems)
{
	fy_generic required, sub;

	required = fy_get(schema, "required");
	if (!fy_is_sequence(required))
		return problems;
	fy_foreach(sub, required) {
		if (fy_is_invalid(fy_get(instance, sub)))
			problems = schema_problem_add(gb, problems,
				"%s: missing required key '%s'",
				path[0] ? path : "<root>", fy_castp(&sub, ""));
	}
	return problems;
}

/*
 * "dependentRequired" and "dependentSchemas", and the older "dependencies"
 * that holds either for each key.
 */
static fy_generic schema_validate_dependent_required(
						struct fy_generic_builder *gb,
						fy_generic schema, fy_generic instance,
						const char *path, fy_generic problems)
{
	static const char * const keywords[] = {
		"dependentRequired", "dependencies",
	};
	fy_generic dependencies, dependency, key, sub;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(keywords); i++) {
		dependencies = fy_get(schema, keywords[i]);
		if (!fy_is_mapping(dependencies))
			continue;
		fy_foreach(key, dependencies) {
			if (fy_is_invalid(fy_get(instance, key)))
				continue;
			dependency = fy_get(dependencies, key);
			if (!fy_is_sequence(dependency))
				continue;
			fy_foreach(sub, dependency) {
				if (fy_is_valid(fy_get(instance, sub)))
					continue;
				problems = schema_problem_add(gb, problems,
					"%s: key '%s' requires key '%s'",
					path[0] ? path : "<root>",
					fy_castp(&key, ""), fy_castp(&sub, ""));
			}
		}
	}
	return problems;
}

static fy_generic schema_validate_dependent_schemas(
						struct fy_generic_builder *gb,
						const struct schema_scope *scope,
						fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth,
						unsigned char *seen)
{
	static const char * const keywords[] = {
		"dependentSchemas", "dependencies",
	};
	fy_generic dependencies, dependency, key;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(keywords); i++) {
		dependencies = fy_get(schema, keywords[i]);
		if (!fy_is_mapping(dependencies))
			continue;
		fy_foreach(key, dependencies) {
			if (fy_is_invalid(fy_get(instance, key)))
				continue;
			dependency = fy_get(dependencies, key);
			/* the list form of "dependencies" is not a schema */
			if (i && fy_is_sequence(dependency))
				continue;
			problems = schema_validate(gb, scope, dependency,
				instance, path, problems, depth + 1, seen);
		}
	}
	return problems;
}

static fy_generic schema_validate_property_names(
						struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth)
{
	fy_generic prop_names, key, rep;

	prop_names = fy_get(schema, "propertyNames");
	if (!fy_is_mapping(prop_names) &&
	    !fy_generic_is_bool(prop_names))
		return problems;
	fy_foreach(key, instance) {
		rep = schema_validate(gb, scope, prop_names, key, "<key>",
			fy_seq_empty, depth + 1, NULL);
		if (schema_problem_any(rep))
			problems = schema_problem_add(gb, problems,
				"%s: key '%s' fails propertyNames",
				path[0] ? path : "<root>", fy_castp(&key, ""));
	}
	return problems;
}

static fy_generic schema_validate_object_property(
						struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic properties,
						fy_generic pattern_props, fy_generic addl,
						fy_generic key, fy_generic val,
						const char *path, const char *cpath,
						fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic prop_schema, pattern_key, pattern_schema;
	bool property_matched;
	int rc;

	prop_schema = fy_is_mapping(properties) ?
		fy_get(properties, key) : fy_invalid;
	property_matched = fy_is_valid(prop_schema);
	if (property_matched)
		problems = schema_validate(gb, scope, prop_schema, val, cpath,
			problems, depth + 1, NULL);

	if (fy_is_mapping(pattern_props)) {
		fy_foreach(pattern_key, pattern_props) {
			rc = schema_regex_matches(fy_castp(&pattern_key, ""),
				fy_castp(&key, ""));
			if (rc < 0) {
				problems = schema_problem_add(gb, problems,
					"%s: invalid patternProperties pattern '%s'",
					path[0] ? path : "<root>",
					fy_castp(&pattern_key, ""));
				continue;
			}
			if (!rc)
				continue;
			property_matched = true;
			pattern_schema = fy_get(pattern_props, pattern_key);
			problems = schema_validate(gb, scope, pattern_schema, val,
				cpath, problems, depth + 1, NULL);
		}
	}

	if (seen && (property_matched || fy_is_mapping(addl) ||
		     fy_generic_is_bool(addl)))
		*seen = 1;

	if (property_matched || !fy_generic_is_bool(addl)) {
		if (!property_matched &&
		    (fy_is_mapping(addl) || fy_generic_is_bool(addl)))
			problems = schema_validate(gb, scope, addl, val, cpath,
				problems, depth + 1, NULL);
		return problems;
	}
	if (!fy_cast(addl, (_Bool)true))
		problems = schema_problem_add(gb, problems,
			"%s: additional property '%s' not allowed",
			path[0] ? path : "<root>", fy_castp(&key, ""));
	return problems;
}

static fy_generic schema_validate_object_properties(
						struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic properties, addl, pattern_props, key, val;
	char *cpath;
	size_t i = 0;
	unsigned char *mark;

	properties = fy_get(schema, "properties");
	addl = fy_get(schema, "additionalProperties");
	pattern_props = fy_get(schema, "patternProperties");
	fy_foreach(key, instance) {
		mark = seen ? &seen[i++] : NULL;

		val = fy_get(instance, key);
		cpath = schema_path_join(path, fy_castp(&key, ""));
		if (!cpath) {
			problems = schema_problem_add(gb, problems,
				"%s: unable to construct property path",
				path[0] ? path : "<root>");
			continue;
		}
		problems = schema_validate_object_property(gb, scope, properties,
			pattern_props, addl, key, val, path, cpath, problems, depth,
			mark);
		free(cpath);
	}
	return problems;
}

static fy_generic schema_validate_object(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic v;
	size_t n, limit;

	n = fy_len(instance);
	v = fy_get(schema, "minProperties");
	if (schema_nonnegative_size(v, &limit) && n < limit)
		problems = schema_problem_add(gb, problems,
			"%s: property count %zu < minProperties %zu",
			path[0] ? path : "<root>", n, limit);
	v = fy_get(schema, "maxProperties");
	if (schema_nonnegative_size(v, &limit) && n > limit)
		problems = schema_problem_add(gb, problems,
			"%s: property count %zu > maxProperties %zu",
			path[0] ? path : "<root>", n, limit);

	problems = schema_validate_required(gb, schema, instance, path, problems);
	problems = schema_validate_dependent_required(gb, schema, instance, path,
		problems);
	problems = schema_validate_dependent_schemas(gb, scope, schema, instance,
		path, problems, depth, seen);
	problems = schema_validate_property_names(gb, scope, schema, instance, path,
		problems, depth);
	return schema_validate_object_properties(gb, scope, schema, instance, path,
		problems, depth, seen);
}

static fy_generic schema_validate_array_prefix_items(
						struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic prefix_items;
	char *cpath;
	size_t i, limit, n;

	prefix_items = fy_get(schema, "prefixItems");
	if (!fy_is_sequence(prefix_items))
		return problems;
	n = fy_len(instance);
	limit = fy_len(prefix_items);
	if (limit > n)
		limit = n;
	for (i = 0; i < limit; i++) {
		cpath = schema_path_index(path, i);
		if (!cpath) {
			problems = schema_problem_add(gb, problems,
				"%s: unable to construct item path",
				path[0] ? path : "<root>");
			continue;
		}
		problems = schema_validate(gb, scope, fy_get_at(prefix_items, i),
			fy_get_at(instance, i), cpath, problems, depth + 1, NULL);
		free(cpath);
		if (seen)
			seen[i] = 1;
	}
	return problems;
}

static fy_generic schema_validate_array_items(struct fy_generic_builder *gb,
					       const struct schema_scope *scope,
					 fy_generic schema,
					       fy_generic instance, const char *path,
					       fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic prefix_items, items, elem;
	char *cpath;
	size_t i, n;

	items = fy_get(schema, "items");
	if (!fy_is_mapping(items) && !fy_generic_is_bool(items))
		return problems;
	prefix_items = fy_get(schema, "prefixItems");
	i = fy_is_sequence(prefix_items) ? fy_len(prefix_items) : 0;
	n = fy_len(instance);
	for (; i < n; i++) {
		elem = fy_get_at(instance, i);
		cpath = schema_path_index(path, i);
		if (!cpath) {
			problems = schema_problem_add(gb, problems,
				"%s: unable to construct item path",
				path[0] ? path : "<root>");
			continue;
		}
		problems = schema_validate(gb, scope, items, elem, cpath, problems,
			depth + 1, NULL);
		free(cpath);
		if (seen)
			seen[i] = 1;
	}
	return problems;
}

static fy_generic schema_validate_array_limits(struct fy_generic_builder *gb,
					       fy_generic schema, fy_generic instance,
					       const char *path, fy_generic problems)
{
	fy_generic v;
	size_t limit, n;

	n = fy_len(instance);
	v = fy_get(schema, "minItems");
	if (schema_nonnegative_size(v, &limit) && n < limit)
		problems = schema_problem_add(gb, problems,
			"%s: array length %zu < minItems %zu",
			path[0] ? path : "<root>", n, limit);
	v = fy_get(schema, "maxItems");
	if (schema_nonnegative_size(v, &limit) && n > limit)
		problems = schema_problem_add(gb, problems,
			"%s: array length %zu > maxItems %zu",
			path[0] ? path : "<root>", n, limit);
	return problems;
}

static fy_generic schema_validate_unique_items(struct fy_generic_builder *gb,
					       fy_generic schema, fy_generic instance,
					       const char *path, fy_generic problems)
{
	fy_generic v;
	size_t i, j, n;

	v = fy_get(schema, "uniqueItems");
	if (!fy_generic_is_bool(v) || !fy_cast(v, (_Bool)false))
		return problems;
	n = fy_len(instance);
	for (i = 0; i < n; i++) {
		for (j = i + 1; j < n; j++) {
			if (!schema_values_equal(fy_get_at(instance, i),
						 fy_get_at(instance, j)))
				continue;
			return schema_problem_add(gb, problems,
				"%s: array items %zu and %zu are not unique",
				path[0] ? path : "<root>", i, j);
		}
	}
	return problems;
}

static fy_generic schema_validate_contains(struct fy_generic_builder *gb,
					   const struct schema_scope *scope,
					 fy_generic schema,
					   fy_generic instance, const char *path,
					   fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic contains, v, rep, elem;
	size_t limit, contains_count, i = 0;

	contains = fy_get(schema, "contains");
	if (!fy_is_mapping(contains) && !fy_generic_is_bool(contains))
		return problems;
	contains_count = 0;
	fy_foreach(elem, instance) {
		rep = schema_validate(gb, scope, contains, elem, path,
				      fy_seq_empty, depth + 1, NULL);
		if (!schema_problem_any(rep)) {
			contains_count++;
			if (seen)
				seen[i] = 1;
		}
		i++;
	}
	limit = 1;
	v = fy_get(schema, "minContains");
	(void)schema_nonnegative_size(v, &limit);
	if (contains_count < limit)
		problems = schema_problem_add(gb, problems,
			"%s: contains matched %zu items, fewer than %zu",
			path[0] ? path : "<root>", contains_count, limit);
	v = fy_get(schema, "maxContains");
	if (schema_nonnegative_size(v, &limit) && contains_count > limit)
		problems = schema_problem_add(gb, problems,
			"%s: contains matched %zu items, more than %zu",
			path[0] ? path : "<root>", contains_count, limit);
	return problems;
}

static fy_generic schema_validate_array(struct fy_generic_builder *gb,
					const struct schema_scope *scope,
					 fy_generic schema,
					fy_generic instance, const char *path,
					fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	problems = schema_validate_array_prefix_items(gb, scope, schema, instance,
		path, problems, depth, seen);
	problems = schema_validate_array_items(gb, scope, schema, instance, path,
		problems, depth, seen);
	problems = schema_validate_array_limits(gb, schema, instance, path,
		problems);
	problems = schema_validate_unique_items(gb, schema, instance, path,
		problems);
	return schema_validate_contains(gb, scope, schema, instance, path, problems,
		depth, seen);
}

static fy_generic schema_validate_any_of(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic v, sub, rep;
	int matches;

	v = fy_get(schema, "anyOf");
	if (!fy_is_sequence(v))
		return problems;
	matches = 0;
	fy_foreach(sub, v) {
		rep = schema_validate(gb, scope, sub, instance, path, fy_seq_empty,
			depth + 1, seen);
		if (!schema_problem_any(rep)) {
			matches++;
			/* each branch that holds adds what it evaluated */
			if (!seen)
				break;
		}
	}
	if (!matches)
		problems = schema_problem_add(gb, problems,
			"%s: no anyOf branch matched", path[0] ? path : "<root>");
	return problems;
}

static fy_generic schema_validate_all_of(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic v, sub, rep, p;

	v = fy_get(schema, "allOf");
	if (!fy_is_sequence(v))
		return problems;
	/* Every branch must hold: say what each one that fails misses. */
	fy_foreach(sub, v) {
		rep = schema_validate(gb, scope, sub, instance, path, fy_seq_empty,
			depth + 1, seen);
		fy_foreach(p, rep)
			problems = fy_append(gb, problems, p);
	}
	return problems;
}

static fy_generic schema_validate_one_of(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic v, sub, rep;
	int matches;

	v = fy_get(schema, "oneOf");
	if (!fy_is_sequence(v))
		return problems;
	matches = 0;
	fy_foreach(sub, v) {
		rep = schema_validate(gb, scope, sub, instance, path, fy_seq_empty,
			depth + 1, seen);
		if (!schema_problem_any(rep))
			matches++;
	}
	if (matches != 1)
		problems = schema_problem_add(gb, problems,
			"%s: oneOf matched %d branches (expected 1)",
			path[0] ? path : "<root>", matches);
	return problems;
}

static fy_generic schema_validate_not(struct fy_generic_builder *gb,
					const struct schema_scope *scope,
					 fy_generic schema,
					fy_generic instance, const char *path,
					fy_generic problems, unsigned int depth)
{
	fy_generic v, rep;

	v = fy_get(schema, "not");
	if (!fy_is_mapping(v) && !fy_generic_is_bool(v))
		return problems;
	rep = schema_validate(gb, scope, v, instance, path, fy_seq_empty,
		depth + 1, NULL);
	if (!schema_problem_any(rep))
		problems = schema_problem_add(gb, problems,
			"%s: 'not' subschema matched (should not)",
			path[0] ? path : "<root>");
	return problems;
}

static fy_generic schema_validate_conditional(struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic condition, branch, rep;

	condition = fy_get(schema, "if");
	if (!fy_is_mapping(condition) &&
	    !fy_generic_is_bool(condition))
		return problems;
	rep = schema_validate(gb, scope, condition, instance, path, fy_seq_empty,
		depth + 1, seen);
	branch = schema_problem_any(rep) ? fy_get(schema, "else") :
		fy_get(schema, "then");
	if (fy_is_mapping(branch) || fy_generic_is_bool(branch))
		problems = schema_validate(gb, scope, branch, instance, path, problems,
			depth + 1, seen);
	return problems;
}

static fy_generic schema_validate_combining(struct fy_generic_builder *gb,
						const struct schema_scope *scope,
					 fy_generic schema,
						fy_generic instance, const char *path,
						fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	problems = schema_validate_any_of(gb, scope, schema, instance, path,
		problems, depth, seen);
	problems = schema_validate_all_of(gb, scope, schema, instance, path,
		problems, depth, seen);
	problems = schema_validate_one_of(gb, scope, schema, instance, path,
		problems, depth, seen);
	problems = schema_validate_not(gb, scope, schema, instance, path, problems,
		depth);
	return schema_validate_conditional(gb, scope, schema, instance, path,
		problems, depth, seen);
}

/* The properties or items that no other keyword of @schema evaluated. */
static fy_generic schema_validate_unevaluated(struct fy_generic_builder *gb,
					const struct schema_scope *scope,
					 fy_generic schema,
					fy_generic instance, const char *path,
					fy_generic problems, unsigned int depth,
					unsigned char *seen)
{
	bool object = fy_is_mapping(instance), refused;
	fy_generic key = fy_invalid, val;
	char *cpath;
	size_t i, n;

	refused = fy_generic_is_bool(schema) &&
		  !fy_cast(schema, (_Bool)true);
	n = fy_len(instance);
	for (i = 0; i < n; i++) {
		if (seen[i])
			continue;
		seen[i] = 1;
		if (object) {
			key = fy_generic_mapping_get_at_key(instance, i);
			val = fy_get(instance, key);
		} else
			val = fy_get_at(instance, i);

		if (refused && object) {
			problems = schema_problem_add(gb, problems,
				"%s: unevaluated property '%s' not allowed",
				path[0] ? path : "<root>", fy_castp(&key, ""));
			continue;
		}
		if (refused) {
			problems = schema_problem_add(gb, problems,
				"%s: unevaluated item %zu not allowed",
				path[0] ? path : "<root>", i);
			continue;
		}
		cpath = object ? schema_path_join(path, fy_castp(&key, "")) :
				 schema_path_index(path, i);
		if (!cpath) {
			problems = schema_problem_add(gb, problems,
				"%s: unable to construct the path",
				path[0] ? path : "<root>");
			continue;
		}
		problems = schema_validate(gb, scope, schema, val, cpath,
			problems, depth + 1, NULL);
		free(cpath);
	}
	return problems;
}

static fy_generic schema_validate_ref(struct fy_generic_builder *gb,
					const struct schema_scope *scope,
					fy_generic schema, const char *keyword,
					fy_generic instance, const char *path,
					fy_generic problems, unsigned int depth,
					unsigned char *seen)
{
	const struct schema_scope *s;
	const char *ref, *uri, *anchor;
	struct schema_scope frame;
	fy_generic v, target, t;

	v = fy_get(schema, keyword);
	if (!fy_is_string(v))
		return problems;
	ref = fy_castp(&v, "");
	target = schema_registry_resolve(scope->reg, scope->base, ref, &uri,
					 &anchor);
	if (fy_is_invalid(target))
		return schema_problem_add(gb, problems,
			"%s: unresolved %s$ref '%s'", path[0] ? path : "<root>",
			*ref == '#' ? "local " : "", ref);

	/*
	 * A "$dynamicRef" that lands on a "$dynamicAnchor" takes the anchor of
	 * that name from the outermost resource in scope that has one.
	 */
	if (fy_equal(keyword, "$dynamicRef") && anchor &&
	    fy_is_valid(schema_registry_find(scope->reg, uri, anchor, true))) {
		for (s = scope; s; s = s->up) {
			t = schema_registry_find(scope->reg, s->base, anchor,
						 true);
			if (fy_is_invalid(t))
				continue;
			target = t;
			uri = s->base;
		}
	}

	frame = (struct schema_scope){
		.up = scope,
		.reg = scope->reg,
		.base = uri,
		.entered = target,
	};
	return schema_validate(gb, &frame, target, instance, path, problems,
		depth + 1, seen);
}

/*
 * Validate @instance against @schema, accumulating problems into @problems.
 * @path is the JSON-pointer-ish path to the instance node ("" for root).
 * Returns the (possibly extended) problems sequence.
 */
static fy_generic schema_validate(struct fy_generic_builder *gb,
					 const struct schema_scope *scope,
					 fy_generic schema,
					 fy_generic instance, const char *path,
					 fy_generic problems, unsigned int depth,
					 unsigned char *seen)
{
	fy_generic type, id, unevaluated = fy_invalid;
	struct schema_scope frame;
	unsigned char *mask = NULL;
	size_t before, i, n = 0;

	if (fy_is_invalid(schema))
		return problems;
	if (depth > 128)
		return schema_problem_add(gb, problems,
			"%s: schema recursion limit exceeded",
			path[0] ? path : "<root>");
	if (fy_generic_is_bool(schema)) {
		if (!fy_cast(schema, (_Bool)true))
			problems = schema_problem_add(gb, problems,
				"%s: false schema does not allow this value",
				path[0] ? path : "<root>");
		return problems;
	}

	/*
	 * Note the properties or items evaluated here when this schema or one
	 * that applies it in place has an unevaluated* keyword.
	 */
	if (fy_is_mapping(instance))
		unevaluated = fy_get(schema, "unevaluatedProperties");
	else if (fy_is_sequence(instance))
		unevaluated = fy_get(schema, "unevaluatedItems");
	if ((seen || fy_is_valid(unevaluated)) &&
	    (fy_is_mapping(instance) || fy_is_sequence(instance)))
		n = fy_len(instance);
	if (n) {
		mask = calloc(n, 1);
		if (!mask)
			return schema_problem_add(gb, problems,
				"%s: unable to track evaluated locations",
				path[0] ? path : "<root>");
	}
	before = fy_len(problems);

	id = fy_get(schema, "$id");
	if (fy_is_string(id) && scope->entered.v != schema.v) {
		frame = (struct schema_scope){
			.up = scope,
			.reg = scope->reg,
			.base = schema_uri_resource(scope->reg, scope->base,
						    fy_castp(&id, "")),
			.entered = schema,
		};
		if (!frame.base) {
			problems = schema_problem_add(gb, problems,
				"%s: unable to resolve '$id'",
				path[0] ? path : "<root>");
			goto out;
		}
		scope = &frame;
	}

	problems = schema_validate_ref(gb, scope, schema, "$ref", instance,
		path, problems, depth, mask);
	problems = schema_validate_ref(gb, scope, schema, "$dynamicRef",
		instance, path, problems, depth, mask);

	type = fy_get(schema, "type");
	if (fy_is_valid(type) && !schema_check_type(type, instance))
		{
			problems = schema_problem_add(gb, problems,
			"%s: type mismatch", path[0] ? path : "<root>");
			goto out;
		}

	problems = schema_validate_const_enum(gb, schema, instance, path,
		problems);
	if (fy_is_string(instance))
		problems = schema_validate_string(gb, schema, instance, path, problems);
	if (schema_is_numeric(instance))
		problems = schema_validate_numeric(gb, schema, instance, path, problems);
	if (fy_is_mapping(instance))
		problems = schema_validate_object(gb, scope, schema, instance, path,
			problems, depth, mask);
	if (fy_is_sequence(instance))
		problems = schema_validate_array(gb, scope, schema, instance, path,
			problems, depth, mask);
	problems = schema_validate_combining(gb, scope, schema, instance, path,
		problems, depth, mask);
	if (fy_is_valid(unevaluated) && mask)
		problems = schema_validate_unevaluated(gb, scope, unevaluated,
			instance, path, problems, depth, mask);

out:
	/* A schema that fails gives no annotations to the one that applies it */
	if (seen && mask && fy_len(problems) == before) {
		for (i = 0; i < n; i++)
			seen[i] |= mask[i];
	}
	free(mask);
	return problems;
}

fy_generic fyai_schema_validate_with(struct fy_generic_builder *gb,
				    fy_generic schema, fy_generic instance,
				    fy_generic resources)
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_CREATE_ALLOCATOR | FYGBCF_SCOPE_LEADER |
			 FYGBCF_DEDUP_ENABLED,
		.parent = gb,
	};
	struct fy_generic_builder *validation_gb;
	struct schema_registry reg = {};
	struct schema_walk walk = { .reg = &reg, .refs = fy_seq_empty }, other;
	struct schema_document *doc = NULL, *d;
	size_t ndoc = 0;
	struct schema_scope top = { .reg = &reg, .base = "",
				    .entered = fy_invalid };
	fy_generic problems, report, out, key;
	const char *uri;

	validation_gb = fy_generic_builder_create(&gb_cfg);
	if (!validation_gb)
		return fy_mapping(gb, "result", "failed", "problems",
			fy_sequence(gb,
				"<schema>: unable to create validation builder"));

	if (fy_is_invalid(schema)) {
		report = fy_mapping(validation_gb, "result", "ok");
		goto out;
	}

	problems = fy_seq_empty;
	if (schema_registry_add(&reg, "", NULL, false, schema))
		problems = schema_problem_add(validation_gb, problems,
			"<schema>: unable to register the schema");
	problems = schema_check_supported(validation_gb, &walk, "", schema,
					  "<schema>", problems, 0);
	if (fy_is_mapping(resources) && fy_len(resources)) {
		doc = calloc(fy_len(resources), sizeof(*doc));
		if (!doc)
			problems = schema_problem_add(validation_gb, problems,
				"<schema>: unable to register the resources");
	}
	if (doc) {
		/* declare all of them first; any one can name another */
		fy_foreach(key, resources) {
			other = (struct schema_walk){ .reg = &reg,
						      .refs = fy_seq_empty };
			d = &doc[ndoc++];
			d->first = reg.count;
			uri = schema_uri_resource(&reg, "", fy_castp(&key, ""));
			if (!uri || schema_registry_add(&reg, uri, NULL, false,
						fy_get(resources, key))) {
				problems = schema_problem_add(validation_gb,
					problems,
					"%s: unable to register the schema",
					fy_castp(&key, ""));
				continue;
			}
			d->problems = schema_check_supported(validation_gb,
				&other, uri, fy_get(resources, key), uri,
				fy_seq_empty, 0);
			d->refs = other.refs;
			d->end = reg.count;
		}
	}
	problems = schema_check_refs(validation_gb, &walk, doc, ndoc, problems);
	if (schema_problem_any(problems)) {
		report = fy_mapping(validation_gb, "result", "failed",
				       "problems", problems);
		goto out;
	}

	problems = schema_validate(validation_gb, &top, schema, instance, "",
				   fy_seq_empty, 0, NULL);
	if (schema_problem_any(problems))
		report = fy_mapping(validation_gb, "result", "failed",
				       "problems", problems);
	else
		report = fy_mapping(validation_gb, "result", "ok");

out:
	out = fy_gb_internalize(gb, report);
	schema_registry_cleanup(&reg);
	free(doc);
	fy_generic_builder_destroy(validation_gb);
	return out;
}

fy_generic fyai_schema_validate(struct fy_generic_builder *gb,
			       fy_generic schema, fy_generic instance)
{
	return fyai_schema_validate_with(gb, schema, instance, fy_invalid);
}

char *fyai_schema_report_string(fy_generic report)
{
	const char *sep = "";
	const char *problem;
	fy_generic problems, p;
	size_t len = 1, left;
	char *out, *w;
	int n;

	if (fyai_schema_valid(report))
		return NULL;
	problems = fy_get(report, "problems", fy_seq_empty);
	fy_foreach(p, problems) {
		problem = fy_str(p);
		len += strlen(problem ? problem : "") + 2;
	}
	out = malloc(len);
	if (!out)
		return NULL;
	w = out;
	*w = '\0';
	left = len;
	fy_foreach(p, problems) {
		problem = fy_str(p);
		/* @len covers each problem plus the separator. */
		n = snprintf(w, left, "%s%s", sep, problem ? problem : "");
		if (n < 0 || (size_t)n >= left)
			break;
		w += n;
		left -= (size_t)n;
		sep = "; ";
	}
	return out;
}
