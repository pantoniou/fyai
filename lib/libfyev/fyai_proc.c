/*
 * fyai_proc.c - process helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <signal.h>
#include <unistd.h>

#include "fyai_proc.h"

int fyai_kill_group(pid_t pid, int sig)
{
	static const char msg[] = "fyai: refused to signal the process group of pid <= 1\n";
	ssize_t n;

	if (pid <= 1) {
		n = write(STDERR_FILENO, msg, sizeof(msg) - 1);
		(void)n;
		errno = EINVAL;
		return -1;
	}
	return kill(-pid, sig);
}
