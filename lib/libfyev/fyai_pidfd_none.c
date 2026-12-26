/*
 * fyai_pidfd_none.c - hosts with no pidfd
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef __linux__

#include <errno.h>

#include "fyai_pidfd.h"

int fyai_pidfd_open(pid_t pid)
{
	(void)pid;
	return -ENOSYS;
}

int fyai_pidfd_pid(int pidfd, pid_t *pid)
{
	(void)pidfd;
	(void)pid;
	return -ENOSYS;
}

int fyai_pidfd_alive(int pidfd)
{
	(void)pidfd;
	return -ENOSYS;
}

#endif /* !__linux__ */
