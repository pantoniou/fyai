/*
 * fyai_proc.h - process helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_PROC_H
#define FYAI_PROC_H

#include <stddef.h>
#include <sys/types.h>
#include <libfyaml/libfyaml-util.h>

/*
 * Send @sig to the process group of @pid, as kill(-@pid, @sig) does. Refuse a
 * @pid of 1 or less with EINVAL and a line on standard error: kill(-1)
 * signals every process of the user, and a pid of 1 is what a process in a PID
 * namespace of its own may name itself. Safe after fork().
 */
int fyai_kill_group(pid_t pid, int sig)
	FY_EXPORT;

/*
 * Read at most @max pids from the procfs children file @path into @out, and
 * return how many. Linux only.
 */
size_t fyai_proc_children_read(const char *path, pid_t *out, size_t max)
	FY_EXPORT;

#endif
