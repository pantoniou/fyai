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

size_t fynet_write_response(void *ptr, size_t size, size_t nmemb, void *userdata);
int fynet_append_header(struct curl_slist **headers, const char *header);
char *fynet_make_header(const char *prefix, const char *value);

#endif
