/*
 * fyai_transport_os.h - what the transport asks of the kernel
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_TRANSPORT_OS_H
#define FYAI_TRANSPORT_OS_H

#include <stdint.h>
#include <sys/types.h>

/* The system hands the credentials of the sender of a message to the receiver. */
#ifdef __linux__
#define FYAI_TRANSPORT_PEER_CREDENTIALS 1
#endif

/*
 * Private to the broker. Each fails with a negative errno, -ENOSYS on a host
 * with no verification of a sender.
 */

/* Return 1 if @pid is in the subtree @root of the cgroup, 0 if not. */
int fyai_transport_os_in_cgroup(const char *root, pid_t pid);
/* The inode of a namespace of @pid (0 for this process); @ns is an enum fyai_transport_ns. */
int fyai_transport_os_ns_ino(pid_t pid, int ns, uint64_t *ino);
/* Ask the kernel to attach the credentials of the sender to each message of @channel. */
int fyai_transport_os_channel_prepare(int channel);

#endif
