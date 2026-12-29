/*
 * fyai_ns_none.c - no namespaces on this system
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifndef __linux__

#include <errno.h>

#include "fyai_ns.h"

bool fyai_ns_usable(void)
{
	return false;
}

bool fyai_ns_hide_usable(void)
{
	return false;
}

int fyai_ns_hide(const char *const *paths, size_t n,
		 const struct fyai_sandbox_mount *mount, size_t mount_n,
		 const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
		 struct fyai_ns_exit *parent_exit)
{
	(void)parent_exit;
	(void)paths;
	(void)n;
	(void)mount;
	(void)mount_n;
	(void)tmpfs;
	(void)tmpfs_n;
	errno = ENOTSUP;
	return -1;
}

bool fyai_ns_tmpfs_ready(const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
			 bool view)
{
	(void)tmpfs;
	(void)view;
	return !tmpfs_n;
}

int fyai_ns_mounts(const struct fyai_sandbox_mount *mount, size_t n, bool late)
{
	(void)mount;
	(void)n;
	(void)late;
	errno = ENOTSUP;
	return -1;
}

int fyai_ns_holder(const char *const *paths, size_t n, int hold, int owner,
		   pid_t *waiter, pid_t *init,
		   const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
		   long grace_ms)
{
	(void)paths;
	(void)n;
	(void)hold;
	(void)owner;
	(void)waiter;
	(void)init;
	(void)tmpfs;
	(void)tmpfs_n;
	(void)grace_ms;
	errno = ENOTSUP;
	return -1;
}

void fyai_ns_on_parent_exit(struct fyai_ns_exit *parent_exit,
			    void (*fn)(void *arg), void *arg)
{
	(void)parent_exit;
	(void)fn;
	(void)arg;
}

int fyai_ns_outer(struct fyai_ns_exit *parent_exit)
{
	(void)parent_exit;
	return 0;
}

int fyai_ns_drop_capabilities(void)
{
	errno = ENOTSUP;
	return -1;
}

#endif /* !__linux__ */
