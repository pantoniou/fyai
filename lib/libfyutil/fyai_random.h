/*
 * fyai_random.h - random bytes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_RANDOM_H
#define FYAI_RANDOM_H

#include <stddef.h>
#include <libfyaml/libfyaml-util.h>

/* Fill @buf with @size bytes from the entropy source of the system. */
void fyai_random(void *buf, size_t size)
	FY_EXPORT;

#endif
