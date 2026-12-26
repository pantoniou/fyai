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
#include <fcntl.h>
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

size_t fyai_proc_children_read(const char *path, pid_t *out, size_t max)
{
	char buf[1024];
	size_t count = 0;
	ssize_t n, i;
	long v = 0;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	/*
	 * The list has no size limit, and a read can end inside a number. A pid
	 * counts only when the blank after it was read: a part of a pid is the
	 * pid of another process.
	 */
	while (count < max) {
		n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		for (i = 0; i < n && count < max; i++) {
			if (buf[i] >= '0' && buf[i] <= '9') {
				v = v * 10 + (buf[i] - '0');
			} else {
				if (v > 0)
					out[count++] = (pid_t)v;
				v = 0;
			}
		}
	}
	close(fd);
	return count;
}
