/*
 * fyai_cover.c - the parts of a cover that every system has
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <unistd.h>

#include "fyai_cover_priv.h"

/* The grace time of a holder until fyai_cover_set_grace() gives one. */
#define COVER_GRACE_MS 2000

struct fyai_cover *fyai_cover_create(void)
{
	struct fyai_cover *cover = calloc(1, sizeof(*cover));

	if (cover)
		cover->grace_ms = COVER_GRACE_MS;
	return cover;
}

void fyai_cover_set_grace(struct fyai_cover *cover, long ms)
{
	cover->grace_ms = ms;
}

void fyai_cover_destroy(struct fyai_cover *cover)
{
	if (!cover)
		return;
	if (cover->owner && cover->hold_fd >= 0)
		close(cover->hold_fd);
	free(cover->paths);
	free(cover->tmpfs);
	free(cover);
}

pid_t fyai_cover_holder(const struct fyai_cover *cover)
{
	return cover->holder;
}

bool fyai_cover_owner(const struct fyai_cover *cover)
{
	return cover->owner;
}
