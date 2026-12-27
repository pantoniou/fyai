/* SPDX-License-Identifier: MIT */
#ifndef FYAI_HEX_H
#define FYAI_HEX_H

#include <stdbool.h>
#include <stddef.h>

/* The value of a lowercase hex digit, or -1. */
int fyut_hex_nibble(char c);

/*
 * Decode lowercase hex text into bytes and store the count, which is half the
 * length of the text. Return 0, or -1 with errno set to EINVAL for an odd
 * length or a character that is not a lowercase hex digit.
 */
int fyut_hex_decode(const char *text, unsigned char *bytes, size_t *count);

/* True when @id is exactly @length lowercase hex digits. */
bool fyai_hex_id_valid(const char *id, size_t length);

/*
 * Decode the hex digits of @text, blanks ignored, into a malloc'd buffer of
 * *@lenp bytes. Return NULL for an odd count, another character, or no byte.
 */
unsigned char *fyai_hex_decode(const char *text, size_t *lenp);
/*
 * A hexdump of @len bytes at @data, 16 to a row, as "OFFSET  HEX  |TEXT|".
 * @base is the file offset of @data. Return a malloc'd string or NULL.
 */
char *fyai_hexdump(const void *data, size_t len, size_t base);

#endif
