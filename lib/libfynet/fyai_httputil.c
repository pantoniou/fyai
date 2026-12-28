/*
 * fyai_httputil.c - headers and bodies of libcurl
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_buf.h"
#include "fyai_httputil.h"

size_t fynet_write_response(void *ptr, size_t size, size_t nmemb, void *userdata)
{
	struct fyai_buf *buf = userdata;
	size_t bytes;

	bytes = size * nmemb;

	if (!bytes)
		return 0;

	if (fyai_buf_reserve(buf, buf->len + bytes + 1))
		return 0;

	memcpy(buf->data + buf->len, ptr, bytes);
	buf->len += bytes;
	buf->data[buf->len] = '\0';

	return bytes;
}

size_t fynet_write_document(void *ptr, size_t size, size_t nmemb,
			    void *userdata)
{
	const struct fyai_buf *buf = userdata;

	if (size && nmemb > (FYNET_DOCUMENT_MAX - buf->len) / size)
		return 0;
	return fynet_write_response(ptr, size, nmemb, userdata);
}

int fynet_append_header(struct curl_slist **headers, const char *header)
{
	struct curl_slist *next;

	next = curl_slist_append(*headers, header);
	if (!next)
		return -1;

	*headers = next;
	return 0;
}

char *fynet_make_header(const char *prefix, const char *value)
{
	size_t len;
	char *header;

	if (!value)
		return NULL;

	len = strlen(prefix) + strlen(value) + 1;
	header = malloc(len);
	if (!header)
		return NULL;

	snprintf(header, len, "%s%s", prefix, value);
	return header;
}
