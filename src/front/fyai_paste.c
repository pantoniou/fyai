/*
 * fyai_paste.c - shell-quoted path and file: URI parser for bracketed pastes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_paste.h"

static bool paste_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int paste_hex(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* Decode a local file: URI in place. Return false on invalid or remote URIs. */
static bool paste_uri(char *word)
{
	char *in, *out;
	int hi, lo;

	if (strncmp(word, "file://", 7))
		return true;
	in = word + 7;
	if (!strncmp(in, "localhost/", 10))
		in += 9;
	if (*in != '/')
		return false;
	for (out = word; *in; in++) {
		if (*in == '%') {
			hi = paste_hex(in[1]);
			lo = hi < 0 ? -1 : paste_hex(in[2]);
			if (lo < 0)
				return false;
			*out++ = (char)(hi * 16 + lo);
			in += 2;
		} else {
			*out++ = *in;
		}
	}
	*out = '\0';
	return true;
}

static bool paste_is_path(const char *w)
{
	return w[0] == '/' || !strncmp(w, "~/", 2) || !strncmp(w, "./", 2) ||
	       !strncmp(w, "../", 3);
}

/*
 * Parse and unquote one shell-style word at @*pp without executing anything:
 * backslash escapes the next byte, single quotes preserve every byte, and
 * double quotes interpret backslash escapes only before "\"\\$`". Return a
 * heap-allocated string, or NULL on unterminated quotes or trailing backslash.
 */
static char *paste_word(const char **pp, const char *end)
{
	const char *p = *pp;
	char *w = malloc((size_t)(end - p) + 1), *o = w;
	char q = 0;

	if (!w)
		return NULL;
	while (p < end && (q || !paste_space(*p))) {
		if (q == '\'') {
			if (*p == '\'')
				q = 0;
			else
				*o++ = *p;
		} else if (q == '"') {
			if (*p == '"')
				q = 0;
			else if (*p == '\\' && p + 1 < end &&
				 strchr("\"\\$`", p[1]))
				*o++ = *++p;
			else
				*o++ = *p;
		} else if (*p == '\'' || *p == '"') {
			q = *p;
		} else if (*p == '\\') {
			if (++p >= end)
				goto bad;
			*o++ = *p;
		} else {
			*o++ = *p;
		}
		p++;
	}
	if (q)
		goto bad;
	*o = '\0';
	*pp = p;
	return w;
bad:
	free(w);
	return NULL;
}

void fyai_paste_paths_free(char **paths, size_t n)
{
	size_t i;

	for (i = 0; paths && i < n; i++)
		free(paths[i]);
	free(paths);
}

int fyai_paste_paths(const char *text, size_t len, char ***pathsp, size_t *np)
{
	const char *p = text, *end = text + len;
	char **paths;
	size_t n = 0, i;
	char *w;

	*pathsp = NULL;
	*np = 0;
	paths = calloc(FYAI_PASTE_PATHS_MAX, sizeof(*paths));
	if (!paths)
		return -1;
	while (p < end) {
		if (paste_space(*p)) {
			p++;
			continue;
		}
		if (n == FYAI_PASTE_PATHS_MAX)
			goto bad;
		w = paste_word(&p, end);
		if (!w)
			goto bad;
		paths[n++] = w;
		if (!paste_uri(w) || !paste_is_path(w))
			goto bad;
		for (i = 0; w[i]; i++)
			if ((unsigned char)w[i] < 0x20 || w[i] == 0x7f)
				goto bad;
	}
	if (!n)
		goto bad;
	*pathsp = paths;
	*np = n;
	return 0;
bad:
	fyai_paste_paths_free(paths, n);
	return -1;
}
