/*
 * fyai_utf8.c - UTF-8 helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_utf8.h"

size_t fyai_utf8_length(const char *s)
{
	size_t len = 0;

	/* Each byte that is not a continuation byte starts a code point. */
	for (; *s; s++) {
		if (((unsigned char)*s & 0xc0) != 0x80)
			len++;
	}
	return len;
}

size_t fyai_utf8_prefix(const char *s, size_t max)
{
	const char *p;
	size_t len = 0;

	for (p = s; *p; p++)
		if (((unsigned char)*p & 0xc0) != 0x80 && len++ == max)
			break;
	return (size_t)(p - s);
}

ssize_t fyai_utf8_scan(const unsigned char *p, size_t n)
{
	unsigned char lo = 0x80, hi = 0xbf;
	size_t len, i;

	if (p[0] < 0x80)
		return 1;
	if (p[0] >= 0xc2 && p[0] <= 0xdf)
		len = 2;
	else if (p[0] >= 0xe0 && p[0] <= 0xef)
		len = 3;
	else if (p[0] >= 0xf0 && p[0] <= 0xf4)
		len = 4;
	else
		return 0;
	/* The second byte excludes overlong forms, surrogates and > U+10FFFF. */
	if (p[0] == 0xe0)
		lo = 0xa0;
	else if (p[0] == 0xed)
		hi = 0x9f;
	else if (p[0] == 0xf0)
		lo = 0x90;
	else if (p[0] == 0xf4)
		hi = 0x8f;
	for (i = 1; i < len && i < n; i++) {
		if (p[i] < lo || p[i] > hi)
			return 0;
		lo = 0x80;
		hi = 0xbf;
	}
	return n < len ? -1 : (ssize_t)len;
}

bool fyai_utf8_is_c1(const unsigned char *s)
{
	return s[0] == 0xc2 && s[1] >= 0x80 && s[1] <= 0x9f;
}

size_t fyai_utf8_text_len(const unsigned char *s, size_t left)
{
	ssize_t n = fyai_utf8_scan(s, left);

	if (n <= 0)
		return 0;
	if (n == 2 && fyai_utf8_is_c1(s))
		return 0;
	return (size_t)n;
}

bool fyut_data_is_wire_text(const char *data, size_t len)
{
	const unsigned char *p = (const unsigned char *)data;
	ssize_t n;
	size_t i;

	for (i = 0; i < len; i += (size_t)n) {
		n = fyai_utf8_scan(p + i, len - i);
		if (n <= 0)
			return false;
		if (n == 1 && p[i] < 0x20 && p[i] != '\t' && p[i] != '\n' &&
		    p[i] != '\r')
			return false;
		if (n == 1 && p[i] == 0x7f)
			return false;
	}
	return true;
}
