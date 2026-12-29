/*
 * fyai_orphan_none.c - processes that a tool leaves running (no support)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

#include "libfydiag.h"
#include "fyai_event.h"
#include "fyai_loop.h"
#include "fyai_orphan.h"

#ifndef __linux__

struct fyai_orphans {
	char unused;
};

struct fyai_orphans *fyai_orphans_create(struct fyai_loop *loop,
					 struct fyai_diag *diag)
{
	(void)loop;
	(void)diag;
	return calloc(1, sizeof(struct fyai_orphans));
}

void fyai_orphans_destroy(struct fyai_orphans *set)
{
	free(set);
}

void fyai_orphan_subreaper(void)
{
}

void fyai_orphan_namespaced(struct fyai_orphans *set)
{
	(void)set;
}

fy_generic fyai_orphan_children(const struct fyai_orphans *set,
				struct fy_generic_builder *gb)
{
	(void)set;
	return fy_sequence(gb);
}

fy_generic fyai_orphan_note(struct fy_generic_builder *gb, const char *until)
{
	(void)gb;
	(void)until;
	return fy_invalid;
}

void fyai_orphans_track(struct fyai_orphans *set, fy_generic detached)
{
	(void)set;
	(void)detached;
}

fy_generic fyai_orphans_rows(const struct fyai_orphans *set,
			     struct fy_generic_builder *gb)
{
	(void)set;
	return fy_sequence(gb);
}

void fyai_orphan_name(pid_t pid, char *name, size_t size)
{
	(void)pid;
	if (size)
		name[0] = '\0';
}

void fyai_orphan_label(pid_t pid, char *label, size_t size)
{
	(void)pid;
	if (size)
		label[0] = '\0';
}

size_t fyai_orphans_stop(struct fyai_orphans *set, const char *which,
			 const pid_t *members, size_t n, long grace_ms)
{
	(void)set;
	(void)which;
	(void)members;
	(void)n;
	(void)grace_ms;
	return 0;
}

size_t fyai_orphans_count(const struct fyai_orphans *set)
{
	(void)set;
	return 0;
}

void fyai_orphans_sweep(struct fyai_orphans *set, long grace_ms)
{
	(void)set;
	(void)grace_ms;
}

void fyai_orphans_release(struct fyai_orphans *set, long grace_ms)
{
	(void)set;
	(void)grace_ms;
}

void fyai_orphans_abandon(struct fyai_orphans *set)
{
	(void)set;
}

#endif /* !__linux__ */
