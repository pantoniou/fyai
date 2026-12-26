/*
 * fyai_mem.c - clearing of memory that held a secret
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>

#include "fyai_mem.h"

void fyai_secret_clear(void *value, size_t len)
{
	volatile unsigned char *p = value;

	while (len--)
		*p++ = 0;
}

void fyai_secret_clear_and_free(char **value, size_t *len)
{
	if (value && *value) {
		fyai_secret_clear(*value, *len);
		free(*value);
	}

	if (value)
		*value = NULL;
	if (len)
		*len = 0;
}
