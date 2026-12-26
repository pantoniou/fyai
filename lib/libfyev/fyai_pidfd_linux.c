/*
 * fyai_pidfd_linux.c - pidfd on Linux
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef __linux__

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "fyai_pidfd.h"

int fyai_pidfd_open(pid_t pid)
{
	int fd = syscall(SYS_pidfd_open, pid, 0);

	return fd < 0 ? -errno : fd;
}

int fyai_pidfd_pid(int pidfd, pid_t *pid)
{
	char path[64], line[256];
	FILE *fp;
	long value = 0;
	bool found = false;

	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", pidfd);
	fp = fopen(path, "re");
	if (!fp)
		return -errno;
	while (fgets(line, sizeof(line), fp)) {
		if (sscanf(line, "Pid: %ld", &value) == 1) {
			found = true;
			break;
		}
	}
	fclose(fp);
	if (!found)
		return -EIO;
	if (value <= 0)
		return -ESRCH;
	*pid = (pid_t)value;
	return 0;
}

int fyai_pidfd_alive(int pidfd)
{
	int rc = syscall(SYS_pidfd_send_signal, pidfd, 0, NULL, 0);

	return rc < 0 ? -errno : 0;
}

#endif /* __linux__ */
