/*
 * fyai_schema_regex.c - the regular expressions of a schema
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_schema_regex.h"

/* The most memory that one match can ask for in one block. */
#define REGEX_HEAP_MAX		(16u << 20)

#ifndef FYAI_REGEX_PCRE2

#include "cutils.h"
#include "libregexp.h"

/* libregexp asks for a time check once in 10000 steps: 10 million steps. */
#define REGEX_POLLS_MAX		1000
/* The most stack that the recursion of the compiler can use. */
#define REGEX_STACK_MAX		(512u << 10)

/* The bounds of one compile and match; libregexp passes it to the hooks. */
struct regex_budget {
	uintptr_t stack_base;
	unsigned int polls;
};

int lre_check_stack_overflow(void *opaque, size_t alloca_size)
{
	const struct regex_budget *b = opaque;
	/* not the address of a local: ASAN can move those off the stack */
	uintptr_t at = (uintptr_t)__builtin_frame_address(0);
	size_t used;

	used = at < b->stack_base ? b->stack_base - at : at - b->stack_base;
	return used + alloca_size > REGEX_STACK_MAX;
}

int lre_check_timeout(void *opaque)
{
	struct regex_budget *b = opaque;

	return ++b->polls > REGEX_POLLS_MAX;
}

void *lre_realloc(void *opaque, void *ptr, size_t size)
{
	(void)opaque;
	if (!size) {
		free(ptr);
		return NULL;
	}
	return size > REGEX_HEAP_MAX ? NULL : realloc(ptr, size);
}

/*
 * In Unicode mode ECMAScript refuses the escape of a character that needs
 * none, such as "\-" outside a class or "\_". Schemas hold many of those, so
 * drop such a backslash. The result is never longer than @pattern.
 */
static void regex_relax(char *out, const char *pattern)
{
	static const char syntax[] = "^$\\.*+?()[]{}|/";
	bool bracket = false;
	const char *p;
	unsigned char c;

	for (p = pattern; *p; p++) {
		if (*p == '\\' && p[1]) {
			c = (unsigned char)p[1];

			if (!((c == ' ' || (c < 0x80 && ispunct(c))) &&
			      !strchr(syntax, c) && !(bracket && c == '-')))
				*out++ = *p;
			*out++ = *++p;
			continue;
		}
		if (*p == '[')
			bracket = true;
		else if (*p == ']')
			bracket = false;
		*out++ = *p;
	}
	*out = '\0';
}

/* @value as UTF-16; a byte that is not UTF-8 becomes U+FFFD. */
static int regex_utf16(uint16_t *out, const char *value)
{
	const uint8_t *p = (const uint8_t *)value, *next;
	const uint8_t *end = p + strlen(value);
	int n = 0, c;

	while (p < end) {
		c = *p;
		if (c < 0x80) {
			next = p + 1;
		} else {
			c = unicode_from_utf8(p, (int)(end - p), &next);
			if (c < 0 || c > 0x10ffff) {
				c = 0xfffd;
				next = p + 1;
			}
		}
		p = next;
		if (c > 0xffff) {
			c -= 0x10000;
			out[n++] = (uint16_t)(0xd800 | (c >> 10));
			c = 0xdc00 | (c & 0x3ff);
		}
		out[n++] = (uint16_t)c;
	}
	return n;
}

int fyai_schema_regex_match(const char *pattern, const char *value)
{
	struct regex_budget budget = {};
	uint8_t *bytecode = NULL, **capture = NULL;
	uint16_t *text = NULL;
	char *source, error[128];
	size_t len = strlen(value);
	int size, n, rc = FYAI_SCHEMA_REGEX_INVALID;

	budget.stack_base = (uintptr_t)__builtin_frame_address(0);
	source = malloc(strlen(pattern) + 1);
	if (!source)
		return FYAI_SCHEMA_REGEX_LIMIT;
	regex_relax(source, pattern);
	bytecode = lre_compile(&size, error, sizeof(error), source,
			       strlen(source), LRE_FLAG_UNICODE, &budget);
	if (!bytecode)
		goto out;

	rc = FYAI_SCHEMA_REGEX_LIMIT;
	if (len >= REGEX_HEAP_MAX)
		goto out;
	/* UTF-16 has no more units than UTF-8 has bytes. */
	text = malloc((len + 1) * sizeof(*text));
	capture = calloc((size_t)lre_get_alloc_count(bytecode) + 1,
			 sizeof(*capture));
	if (!text || !capture)
		goto out;
	n = regex_utf16(text, value);
	rc = lre_exec(capture, bytecode, (const uint8_t *)text, 0, n, 1,
		      &budget);
	if (rc < 0)
		rc = FYAI_SCHEMA_REGEX_LIMIT;
out:
	free(capture);
	free(text);
	free(bytecode);
	free(source);
	return rc;
}

#else /* FYAI_REGEX_PCRE2 */

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#define REGEX_MATCH_MAX		10000000

/* What "\s" of ECMAScript matches, as members of a class. */
#define REGEX_SPACE \
	"\\t\\n\\u000B\\f\\r \\u00A0\\u1680\\u2000-\\u200A" \
	"\\u2028\\u2029\\u202F\\u205F\\u3000\\uFEFF"

/* What "." of ECMAScript does not match: a line terminator. */
#define REGEX_DOT "[^\\n\\r\\u2028\\u2029]"

/* PCRE2 names a general category by its short form only. */
static const struct regex_category {
	const char *name, *short_name;
} regex_categories[] = {
	{ "Letter", "L" }, { "Cased_Letter", "L&" },
	{ "Uppercase_Letter", "Lu" }, { "Lowercase_Letter", "Ll" },
	{ "Titlecase_Letter", "Lt" }, { "Modifier_Letter", "Lm" },
	{ "Other_Letter", "Lo" }, { "Mark", "M" }, { "Combining_Mark", "M" },
	{ "Nonspacing_Mark", "Mn" }, { "Spacing_Mark", "Mc" },
	{ "Enclosing_Mark", "Me" }, { "Number", "N" },
	{ "Decimal_Number", "Nd" }, { "digit", "Nd" },
	{ "Letter_Number", "Nl" }, { "Other_Number", "No" },
	{ "Punctuation", "P" }, { "punct", "P" },
	{ "Connector_Punctuation", "Pc" }, { "Dash_Punctuation", "Pd" },
	{ "Open_Punctuation", "Ps" }, { "Close_Punctuation", "Pe" },
	{ "Initial_Punctuation", "Pi" }, { "Final_Punctuation", "Pf" },
	{ "Other_Punctuation", "Po" }, { "Symbol", "S" },
	{ "Math_Symbol", "Sm" }, { "Currency_Symbol", "Sc" },
	{ "Modifier_Symbol", "Sk" }, { "Other_Symbol", "So" },
	{ "Separator", "Z" }, { "Space_Separator", "Zs" },
	{ "Line_Separator", "Zl" }, { "Paragraph_Separator", "Zp" },
	{ "Other", "C" }, { "Control", "Cc" }, { "cntrl", "Cc" },
	{ "Format", "Cf" }, { "Unassigned", "Cn" }, { "Private_Use", "Co" },
	{ "Surrogate", "Cs" },
};

/* Write the name of a property at @p, @len bytes, as PCRE2 knows it. */
static char *regex_property(char *o, const char *p, size_t len)
{
	static const char * const prefixes[] = {
		"General_Category=", "gc=", "Script=", "sc=",
	};
	size_t i, n;

	for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		n = strlen(prefixes[i]);
		if (len > n && !strncmp(p, prefixes[i], n)) {
			p += n;
			len -= n;
			break;
		}
	}
	for (i = 0; i < sizeof(regex_categories) /
			sizeof(regex_categories[0]); i++) {
		if (strlen(regex_categories[i].name) == len &&
		    !strncmp(regex_categories[i].name, p, len))
			return stpcpy(o, regex_categories[i].short_name);
	}
	memcpy(o, p, len);
	return o + len;
}

/* Where PCRE2 and ECMAScript differ, say what ECMAScript means. */
static char *regex_translate(const char *pattern)
{
	const char *p, *end;
	bool bracket = false;
	char *out, *o;

	/* the longest translation is that of the two bytes of "\S" */
	out = malloc((sizeof(REGEX_SPACE) + 4) / 2 * strlen(pattern) + 8);
	if (!out)
		return NULL;
	for (p = pattern, o = out; *p; p++) {
		if (*p == '.' && !bracket) {
			o = stpcpy(o, REGEX_DOT);
			continue;
		}
		if (*p != '\\' || !p[1]) {
			if (*p == '[')
				bracket = true;
			else if (*p == ']')
				bracket = false;
			*o++ = *p;
			continue;
		}
		p++;
		if (*p == 's') {
			o = stpcpy(o, bracket ? REGEX_SPACE :
				   "[" REGEX_SPACE "]");
		} else if (*p == 'S' && !bracket) {
			o = stpcpy(o, "[^" REGEX_SPACE "]");
		} else if ((*p == 'p' || *p == 'P') && p[1] == '{' &&
			   (end = strchr(p + 2, '}'))) {
			*o++ = '\\';
			*o++ = *p;
			*o++ = '{';
			o = regex_property(o, p + 2, (size_t)(end - p - 2));
			*o++ = '}';
			p = end;
		} else {
			*o++ = '\\';
			*o++ = *p;
		}
	}
	*o = '\0';
	return out;
}

int fyai_schema_regex_match(const char *pattern, const char *value)
{
	const uint32_t options = PCRE2_UTF | PCRE2_DOLLAR_ENDONLY |
		PCRE2_ALT_BSUX | PCRE2_ALLOW_EMPTY_CLASS |
		PCRE2_MATCH_UNSET_BACKREF | PCRE2_NEVER_BACKSLASH_C;
	pcre2_compile_context *cc = NULL;
	pcre2_match_context *mc = NULL;
	pcre2_match_data *md = NULL;
	pcre2_code *code = NULL;
	PCRE2_SIZE offset;
	char *source;
	int error, rc = FYAI_SCHEMA_REGEX_LIMIT;

	source = regex_translate(pattern);
	cc = pcre2_compile_context_create(NULL);
	mc = pcre2_match_context_create(NULL);
	if (!source || !cc || !mc)
		goto out;
#ifdef PCRE2_EXTRA_ALT_BSUX
	pcre2_set_compile_extra_options(cc, PCRE2_EXTRA_ALT_BSUX);
#endif
	code = pcre2_compile((PCRE2_SPTR)source, PCRE2_ZERO_TERMINATED,
			     options, &error, &offset, cc);
	if (!code) {
		rc = FYAI_SCHEMA_REGEX_INVALID;
		goto out;
	}
	md = pcre2_match_data_create_from_pattern(code, NULL);
	if (!md)
		goto out;
	pcre2_set_match_limit(mc, REGEX_MATCH_MAX);
	pcre2_set_heap_limit(mc, REGEX_HEAP_MAX >> 10);	/* in KiB */
	rc = pcre2_match(code, (PCRE2_SPTR)value, PCRE2_ZERO_TERMINATED, 0, 0,
			 md, mc);
	rc = rc >= 0 ? 1 : rc == PCRE2_ERROR_NOMATCH ? 0 :
	     FYAI_SCHEMA_REGEX_LIMIT;
out:
	pcre2_match_data_free(md);
	pcre2_code_free(code);
	pcre2_match_context_free(mc);
	pcre2_compile_context_free(cc);
	free(source);
	return rc;
}

#endif /* FYAI_REGEX_PCRE2 */
