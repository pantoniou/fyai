/* SPDX-License-Identifier: MIT */
#ifndef FYAI_HEX_H
#define FYAI_HEX_H

#include <stdbool.h>
#include <stddef.h>

/* The value of a lowercase hex digit, or -1. */
int hex_nibble(char c);

/*
 * Decode lowercase hex text into bytes and store the count, which is half the
 * length of the text. Return 0, or -1 with errno set to EINVAL for an odd
 * length or a character that is not a lowercase hex digit.
 */
int hex_decode(const char *text, unsigned char *bytes, size_t *count);

/* True when @id is exactly @length lowercase hex digits. */
bool fyai_hex_id_valid(const char *id, size_t length);

#endif
