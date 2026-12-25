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

/* Each returns an allocated buffer that ends in a NUL, or NULL. */
char *fyai_base64_encode(const unsigned char *data, size_t len);
char *fyai_base64url_encode(const unsigned char *data, size_t len);
unsigned char *fyai_base64url_decode(const char *text, size_t *lenp);
unsigned char *fyai_base64_decode(const char *text, size_t *lenp);
/* The bytes that the base64 @text stands for. It holds no white space. */
size_t fyai_base64_decoded_size(const char *text);

#endif
