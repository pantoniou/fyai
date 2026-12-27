/*
 * fyai_redact.c - white out credentials in text that leaves the process
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <stdbool.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fyai_redact.h"
#include "fyai_mem.h"

static const char *const builtin_headers[] = {
	"authorization", "proxy-authorization", "x-api-key", "api-key",
	"x-goog-api-key", "cookie", "set-cookie", NULL
};

void fyai_redactor_init(struct fyai_redactor *r)
{
	memset(r, 0, sizeof(*r));
}

void fyai_redactor_clear(struct fyai_redactor *r)
{
	size_t i;

	for (i = 0; i < r->nsecrets; i++) {
		fyai_secret_clear(r->secrets[i], strlen(r->secrets[i]));
		free(r->secrets[i]);
	}
	for (i = 0; i < r->nheaders; i++)
		free(r->headers[i]);
	free(r->secrets);
	free(r->headers);
	memset(r, 0, sizeof(*r));
}

static int list_add(char ***list, size_t *n, const char *value)
{
	char **nl, *copy;
	size_t i;

	for (i = 0; i < *n; i++)
		if (!strcmp((*list)[i], value))
			return 0;
	copy = strdup(value);
	if (!copy)
		return -ENOMEM;
	nl = realloc(*list, (*n + 1) * sizeof(**list));
	if (!nl) {
		fyai_secret_clear(copy, strlen(copy));
		free(copy);
		return -ENOMEM;
	}
	*list = nl;
	nl[(*n)++] = copy;
	return 0;
}

int fyai_redactor_add_secret(struct fyai_redactor *r, const char *value)
{
	if (!value || strlen(value) < FYAI_REDACT_MIN_SECRET)
		return -EINVAL;
	return list_add(&r->secrets, &r->nsecrets, value);
}

int fyai_redactor_add_header(struct fyai_redactor *r, const char *name)
{
	if (!name || !*name || strchr(name, ':'))
		return -EINVAL;
	return list_add(&r->headers, &r->nheaders, name);
}

/* Replace @n bytes with the marker, or with '*' when it does not fit. */
static void white_out(char *p, size_t n)
{
	size_t m = sizeof(FYAI_REDACTED) - 1;

	if (n < m) {
		memset(p, '*', n);
		return;
	}
	memset(p, ' ', n);
	memcpy(p, FYAI_REDACTED, m);
}

static bool line_is_header(const char *line, size_t len, const char *name)
{
	size_t n = strlen(name);

	return len > n && !strncasecmp(line, name, n) && line[n] == ':';
}

/* Return the length of the header name at @line, or 0 if it is not one. */
static size_t credential_header(const struct fyai_redactor *r, const char *line,
				size_t len)
{
	const char *const *b;
	size_t i;

	for (b = builtin_headers; *b; b++)
		if (line_is_header(line, len, *b))
			return strlen(*b);
	if (r)
		for (i = 0; i < r->nheaders; i++)
			if (line_is_header(line, len, r->headers[i]))
				return strlen(r->headers[i]);
	return 0;
}

static void redact_header_lines(const struct fyai_redactor *r, char *buf,
				size_t len)
{
	char *p = buf, *end = buf + len;
	char *eol, *tail, *v, *e;
	size_t nlen;

	while (p < end) {
		eol = memchr(p, '\n', end - p);
		tail = eol ? eol : end;
		nlen = credential_header(r, p, tail - p);

		if (nlen) {
			v = p + nlen + 1;
			e = tail;

			while (v < e && (*v == ' ' || *v == '\t'))
				v++;
			/* Keep the line ending. */
			while (e > v && (e[-1] == '\r' || e[-1] == ' ' ||
					 e[-1] == '\t'))
				e--;
			if (e > v)
				white_out(v, e - v);
		}
		p = eol ? eol + 1 : end;
	}
}

static bool token_char(unsigned char c)
{
	return isalnum(c) || strchr("._~+/=-", c);
}

/* The length of the longest secret that starts at @p, or 0. */
static size_t secret_at(const struct fyai_redactor *r, const char *p,
			size_t len)
{
	size_t i, n, best = 0;

	if (!r)
		return 0;
	for (i = 0; i < r->nsecrets; i++) {
		if (r->secrets[i][0] != *p)
			continue;
		n = strlen(r->secrets[i]);
		if (n > best && n <= len && !memcmp(p, r->secrets[i], n))
			best = n;
	}
	return best;
}

/* The length of the token after a "Bearer " that ends before @i, or 0. */
static size_t bearer_at(const char *buf, size_t len, size_t i)
{
	size_t k = i;

	if (i < 7 || strncasecmp(buf + i - 7, "bearer ", 7) ||
	    (i > 7 && isalnum((unsigned char)buf[i - 8])))
		return 0;
	/* Some bearer tokens hold ':', which the token syntax does not have. */
	while (k < len && (token_char(buf[k]) || buf[k] == ':'))
		k++;
	return k - i;
}

/*
 * White out the union of the secrets and the bearer tokens. All of them are
 * found in the text as it came: to white out one before the others are found
 * would hide a part of one that overlaps it. A run is whited out only when the
 * search has passed its end.
 */
static void redact_values(const struct fyai_redactor *r, char *buf, size_t len)
{
	size_t i, n, m, start = 0, end = 0;

	for (i = 0; i < len; i++) {
		if (end && i >= end) {
			white_out(buf + start, end - start);
			end = 0;
		}
		n = secret_at(r, buf + i, len - i);
		m = bearer_at(buf, len, i);
		if (m > n)
			n = m;
		if (!n)
			continue;
		if (!end)
			start = i;
		if (i + n > end)
			end = i + n;
	}
	if (end)
		white_out(buf + start, end - start);
}

void fyai_redact(const struct fyai_redactor *r, char *buf, size_t len)
{
	redact_values(r, buf, len);
	redact_header_lines(r, buf, len);
}

char *fyai_redact_dup(const struct fyai_redactor *r, const char *s)
{
	char *copy = s ? strdup(s) : NULL;

	if (copy)
		fyai_redact(r, copy, strlen(copy));
	return copy;
}
