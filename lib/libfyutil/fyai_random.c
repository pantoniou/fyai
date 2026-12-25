/*
 * fyai_random.c - random bytes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdint.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "fyai_random.h"

void fyai_random(void *buf, size_t size)
{
	struct timespec ts;
	uint64_t mix;
	unsigned char *p = buf;
	size_t i, n;

	/* getentropy() gives at most 256 bytes in one call. */
	for (i = 0; i < size; i += n) {
		n = size - i < 256 ? size - i : 256;
		if (getentropy(p + i, n))
			break;
	}
	if (i >= size)
		return;
	/* No entropy source: mix the clock and the process, enough for jitter. */
	clock_gettime(CLOCK_MONOTONIC, &ts);
	mix = (uint64_t)ts.tv_sec << 32 ^ (uint64_t)ts.tv_nsec ^ ((uint64_t)getpid() << 16);
	for (i = 0; i < size; i++) {
		mix = mix * 6364136223846793005ULL + 1442695040888963407ULL;
		p[i] = (unsigned char)(mix >> 56);
	}
}
