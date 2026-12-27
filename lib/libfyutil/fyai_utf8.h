/*
 * fyai_utf8.h - UTF-8 helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_UTF8_H
#define FYAI_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/*
 * Scan the UTF-8 character at @p, which has @n >= 1 bytes. Return its length,
 * 0 when the bytes are not a valid character, or -1 when the @n bytes are
 * the start of a valid character that needs more bytes.
 */
ssize_t fyai_utf8_scan(const unsigned char *p, size_t n);

/* Whether the two-byte sequence at @s is a C1 control, U+0080..U+009F. */
bool fyai_utf8_is_c1(const unsigned char *s);

/*
 * Length of the character at @s of @left bytes, or 0 when it is not valid
 * UTF-8 or is a C1 control.
 */
size_t fyai_utf8_text_len(const unsigned char *s, size_t left);

/* The number of code points of the valid UTF-8 string @s. */
size_t fyai_utf8_length(const char *s);

/* The bytes that the first @max code points of the valid UTF-8 @s take. */
size_t fyai_utf8_prefix(const char *s, size_t max);

/* True when JSON can carry @data unchanged as UTF-8 text. */
bool fyut_data_is_wire_text(const char *data, size_t len);

#endif
