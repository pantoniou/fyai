/*
 * fyai_transport_os_linux.c - /proc and peer credentials
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef __linux__

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "fyai_transport.h"
#include "fyai_transport_os.h"

/* Return 1 if @pid is in the subtree @root, 0 if not, or a negative errno. */
int fyai_transport_os_in_cgroup(const char *root, pid_t pid)
{
	char path[64], line[4096];
	size_t rlen = strlen(root);
	FILE *fp;
	int found = 0;
	size_t len;
	const char *p;

	snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)pid);
	fp = fopen(path, "re");
	if (!fp)
		return -errno;

	while (fgets(line, sizeof(line), fp)) {
		len = strlen(line);

		if (len && line[len - 1] == '\n')
			line[--len] = '\0';
		else
			continue;	/* an over-long line is not a match */
		if (strncmp(line, "0::", 3))
			continue;
		p = line + 3;
		found = !strncmp(p, root, rlen) &&
			(p[rlen] == '\0' || p[rlen] == '/');
		break;
	}
	fclose(fp);
	return found;
}

static const char *const ns_dirs[FYAI_NS_COUNT] = {
	[FYAI_NS_NET] = "net",
	[FYAI_NS_MNT] = "mnt",
	[FYAI_NS_PID] = "pid",
};

/* Store the inode of a namespace of @pid, or of this process for pid 0. */
int fyai_transport_os_ns_ino(pid_t pid, int ns, uint64_t *ino)
{
	char path[64];
	struct stat st;

	if (pid)
		snprintf(path, sizeof(path), "/proc/%d/ns/%s", (int)pid,
			 ns_dirs[ns]);
	else
		snprintf(path, sizeof(path), "/proc/self/ns/%s", ns_dirs[ns]);
	if (stat(path, &st) < 0)
		return -errno;
	*ino = st.st_ino;
	return 0;
}

int fyai_transport_os_channel_prepare(int channel)
{
	int on = 1;

	if (setsockopt(channel, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) < 0)
		return -errno;
	return 0;
}

#endif /* __linux__ */
