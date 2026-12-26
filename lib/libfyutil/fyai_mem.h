/* SPDX-License-Identifier: MIT */
#ifndef FYAI_MEM_H
#define FYAI_MEM_H

#include <stddef.h>

/* Zero @len bytes; the compiler does not remove the writes. */
void fyai_secret_clear(void *value, size_t len);
/* Clear and free *@value, and set *@value and *@len to nothing. */
void fyai_secret_clear_and_free(char **value, size_t *len);

#endif
