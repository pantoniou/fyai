/* SPDX-License-Identifier: MIT */
#ifndef FYAI_HEX_H
#define FYAI_HEX_H

#include <stddef.h>

/* The value of a lowercase hex digit, or -1. */
int hex_nibble(char c);

/*
 * Decode lowercase hex text into bytes and store the count, which is half the
 * length of the text. Return 0, or -1 with errno set to EINVAL for an odd
 * length or a character that is not a lowercase hex digit.
 */
int hex_decode(const char *text, unsigned char *bytes, size_t *count);

#endif
