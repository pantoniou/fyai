/*
 * fyai_base64.c - base64 codecs
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>

#include "fyai_base64.h"

/*
 * Standard base64 with padding, which is what a data URL and an Anthropic
 * image source carry. The base64url form below drops the padding and
 * renames two characters, so the two are separate functions of one encoder.
 */
char *fyai_base64_encode(const unsigned char *data, size_t len)
{
	size_t cap = 4 * ((len + 2) / 3) + 1;
	char *out;
	int n;

	out = malloc(cap);
	if (!out)
		return NULL;
	n = EVP_EncodeBlock((unsigned char *)out, data, (int)len);
	if (n < 0) {
		free(out);
		return NULL;
	}
	out[n] = '\0';
	return out;
}

char *fyai_base64url_encode(const unsigned char *data, size_t len)
{
	size_t cap = 4 * ((len + 2) / 3) + 1;
	char *out = malloc(cap);
	int n, i;

	if (!out)
		return NULL;
	n = EVP_EncodeBlock((unsigned char *)out, data, (int)len);
	if (n < 0) {
		free(out);
		return NULL;
	}
	while (n && out[n - 1] == '=')
		n--;
	for (i = 0; i < n; i++) {
		if (out[i] == '+')
			out[i] = '-';
		else if (out[i] == '/')
			out[i] = '_';
	}
	out[n] = '\0';
	return out;
}

unsigned char *fyai_base64url_decode(const char *text, size_t *lenp)
{
	size_t len, pad, i;
	char *tmp;
	unsigned char *out;
	int n;

	if (!text || !lenp)
		return NULL;
	len = strlen(text);
	if (len > 1024 * 1024 || len % 4 == 1)
		return NULL;
	for (i = 0; i < len; i++) {
		if (!((text[i] >= 'A' && text[i] <= 'Z') ||
		      (text[i] >= 'a' && text[i] <= 'z') ||
		      (text[i] >= '0' && text[i] <= '9') ||
		      text[i] == '-' || text[i] == '_'))
			return NULL;
	}
	pad = (4 - len % 4) % 4;
	tmp = malloc(len + pad + 1);
	if (!tmp)
		return NULL;
	memcpy(tmp, text, len);
	for (i = 0; i < len; i++) {
		if (tmp[i] == '-')
			tmp[i] = '+';
		else if (tmp[i] == '_')
			tmp[i] = '/';
	}
	memset(tmp + len, '=', pad);
	tmp[len + pad] = '\0';
	out = malloc(3 * ((len + pad) / 4) + 1);
	if (!out) {
		free(tmp);
		return NULL;
	}
	n = EVP_DecodeBlock(out, (unsigned char *)tmp, (int)(len + pad));
	free(tmp);
	if (n < (int)pad) {
		free(out);
		return NULL;
	}
	n -= (int)pad;
	out[n] = '\0';
	*lenp = (size_t)n;
	return out;
}

size_t fyai_base64_decoded_size(const char *text)
{
	size_t n = strlen(text);

	while (n && text[n - 1] == '=')
		n--;
	/* Four characters carry three bytes. */
	return n / 4 * 3 + n % 4 * 3 / 4;
}

/*
 * Decode base64 @text in the standard or the URL alphabet, with or without
 * padding. White space is skipped. The result is a buffer that the caller
 * owns, NUL terminated past @lenp. Return NULL for text that is not base64
 * or that holds no byte.
 */
unsigned char *fyai_base64_decode(const char *text, size_t *lenp)
{
	unsigned char *out;
	size_t n = 0, bits = 0;
	unsigned int acc = 0;
	int v;

	if (!text || !lenp)
		return NULL;
	out = malloc(strlen(text) / 4 * 3 + 4);
	if (!out)
		return NULL;
	for (; *text && *text != '='; text++) {
		if (*text >= 'A' && *text <= 'Z')
			v = *text - 'A';
		else if (*text >= 'a' && *text <= 'z')
			v = *text - 'a' + 26;
		else if (*text >= '0' && *text <= '9')
			v = *text - '0' + 52;
		else if (*text == '+' || *text == '-')
			v = 62;
		else if (*text == '/' || *text == '_')
			v = 63;
		else if (strchr(" \t\r\n", *text))
			continue;
		else
			goto err;
		acc = acc << 6 | (unsigned int)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[n++] = (unsigned char)(acc >> bits);
			acc &= (1u << bits) - 1;
		}
	}
	/* Only padding and white space can follow the first '='. */
	if (!n || text[strspn(text, "= \t\r\n")])
		goto err;
	out[n] = '\0';
	*lenp = n;
	return out;
err:
	free(out);
	return NULL;
}
