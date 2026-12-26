/*
 * fyai_transport_os_none.c - hosts that cannot verify a sender
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef __linux__

#include <errno.h>

#include "fyai_transport_os.h"

int fyai_transport_os_in_cgroup(const char *root, pid_t pid)
{
	(void)root;
	(void)pid;
	return -ENOSYS;
}

int fyai_transport_os_ns_ino(pid_t pid, int ns, uint64_t *ino)
{
	(void)pid;
	(void)ns;
	(void)ino;
	return -ENOSYS;
}

int fyai_transport_os_channel_prepare(int channel)
{
	(void)channel;
	return -ENOSYS;
}

#endif /* !__linux__ */
