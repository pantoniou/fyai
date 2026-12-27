/*
 * fyai_base64.h - base64 codecs
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_BASE64_H
#define FYAI_BASE64_H

#include <stddef.h>
#include <libfyaml/libfyaml-util.h>

/* Each returns an allocated buffer that ends in a NUL, or NULL. */
char *fyai_base64_encode(const unsigned char *data, size_t len)
	FY_EXPORT;
char *fyai_base64url_encode(const unsigned char *data, size_t len)
	FY_EXPORT;
unsigned char *fyai_base64url_decode(const char *text, size_t *lenp)
	FY_EXPORT;
unsigned char *fyai_base64_decode(const char *text, size_t *lenp)
	FY_EXPORT;
/* The bytes that the base64 @text stands for. It holds no white space. */
size_t fyai_base64_decoded_size(const char *text)
	FY_EXPORT;

#endif
