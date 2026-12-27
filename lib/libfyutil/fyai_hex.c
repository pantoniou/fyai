/*
 * fyai_hex.c - lower-case hexadecimal
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

#include "fyai_hex.h"

int fyut_hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

int fyut_hex_decode(const char *text, unsigned char *bytes, size_t *count)
{
	size_t length = strlen(text), i;
	int high, low;

	if (length & 1) {
		errno = EINVAL;
		return -1;
	}
	for (i = 0; i < length / 2; i++) {
		high = fyut_hex_nibble(text[i * 2]);
		low = fyut_hex_nibble(text[i * 2 + 1]);
		if (high < 0 || low < 0) {
			errno = EINVAL;
			return -1;
		}
		bytes[i] = (unsigned char)(high << 4 | low);
	}
	*count = length / 2;
	return 0;
}

bool fyai_hex_id_valid(const char *id, size_t length)
{
	size_t i;

	if (!id)
		return false;
	for (i = 0; i < length; i++)
		if (fyut_hex_nibble(id[i]) < 0)
			return false;
	return !id[length];
}

unsigned char *fyai_hex_decode(const char *text, size_t *lenp)
{
	unsigned char *out;
	size_t n = 0;
	int hi = -1, v;

	if (!text || !lenp)
		return NULL;
	out = malloc(strlen(text) / 2 + 1);
	if (!out)
		return NULL;
	for (; *text; text++) {
		if (*text == ' ' || *text == '\t' || *text == '\r' ||
		    *text == '\n')
			continue;
		if (*text >= '0' && *text <= '9')
			v = *text - '0';
		else if (*text >= 'a' && *text <= 'f')
			v = *text - 'a' + 10;
		else if (*text >= 'A' && *text <= 'F')
			v = *text - 'A' + 10;
		else
			goto err;
		if (hi < 0) {
			hi = v;
			continue;
		}
		out[n++] = (unsigned char)(hi << 4 | v);
		hi = -1;
	}
	if (hi >= 0 || !n)
		goto err;
	out[n] = 0;
	*lenp = n;
	return out;
err:
	free(out);
	return NULL;
}

char *fyai_hexdump(const void *data, size_t len, size_t base)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *p = data;
	size_t rows = (len + 15) / 16, r, i, n;
	/* An offset of 16 digits makes the longest row, of less than 96 bytes. */
	const size_t width = 96;
	char *out, *o;

	if (len > SIZE_MAX / width)
		return NULL;
	out = malloc(rows * width + 1);
	if (!out)
		return NULL;
	o = out;
	for (r = 0; r < rows; r++) {
		n = len - r * 16 < 16 ? len - r * 16 : 16;
		o += snprintf(o, rows * width + 1 - (size_t)(o - out), "%08zx ",
			      base + r * 16);
		for (i = 0; i < 16; i++) {
			if (i == 8)
				*o++ = ' ';
			if (i < n) {
				*o++ = ' ';
				*o++ = hex[p[r * 16 + i] >> 4];
				*o++ = hex[p[r * 16 + i] & 15];
			} else {
				*o++ = ' ';
				*o++ = ' ';
				*o++ = ' ';
			}
		}
		*o++ = ' ';
		*o++ = ' ';
		*o++ = '|';
		for (i = 0; i < n; i++)
			*o++ = p[r * 16 + i] >= 32 && p[r * 16 + i] < 127 ?
			       (char)p[r * 16 + i] : '.';
		*o++ = '|';
		*o++ = '\n';
	}
	*o = '\0';
	return out;
}
