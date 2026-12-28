/*
 * fyai_httputil.h - headers and bodies of libcurl
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_HTTPUTIL_H
#define FYAI_HTTPUTIL_H

#include <stddef.h>

#include <curl/curl.h>
#include <libfyaml/libfyaml-util.h>

size_t fynet_write_response(void *ptr, size_t size, size_t nmemb, void *userdata)
	FY_EXPORT;
/* The most that fynet_write_document() takes. */
#define FYNET_DOCUMENT_MAX	(1u << 20)

/*
 * The same, for a document from a server that can be hostile: a body past
 * FYNET_DOCUMENT_MAX ends the transfer.
 */
size_t fynet_write_document(void *ptr, size_t size, size_t nmemb,
			    void *userdata)
	FY_EXPORT;
int fynet_append_header(struct curl_slist **headers, const char *header)
	FY_EXPORT;
char *fynet_make_header(const char *prefix, const char *value)
	FY_EXPORT;

#endif
