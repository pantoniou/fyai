/*
 * fyai_ns_linux.h - namespaces and mounts on Linux
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_NS_LINUX_H
#define FYAI_NS_LINUX_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "fyai_sandbox.h"

int view_namespace(bool pid_namespace);
pid_t view_clone_init(void);
int view_drop_capabilities(void);
int view_mount_tmpfs(const struct fyai_sandbox_path *paths, size_t n, const char *scratch);
bool linux_namespace_usable(void);
bool linux_hide_usable(void);
bool linux_tmpfs_ready(const struct fyai_sandbox_path *paths, size_t n, bool view);
int linux_mounts(const struct fyai_sandbox_mount *mounts, size_t n, bool late);
void linux_on_parent_exit(void (*fn)(void *arg), void *arg);
int linux_outer(void);
int linux_hide(const char *const *paths, size_t n,
		     const struct fyai_sandbox_mount *mounts, size_t mounts_n, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n);
void linux_set_grace(long ms);
int linux_holder(const char *const *paths, size_t n, int hold,
		       int owner, pid_t *waiter, pid_t *init, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n);
int linux_drop_capabilities(void);

#endif
