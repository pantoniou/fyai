/*
 * fyai_pidfd.h - process identity by pidfd
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_PIDFD_H
#define FYAI_PIDFD_H

#include <sys/types.h>
#include <libfyaml/libfyaml-util.h>

/*
 * Each returns 0 or a file descriptor, or a negative errno; -ENOSYS when the
 * system has none. A pidfd names a process in every namespace.
 */
int fyai_pidfd_open(pid_t pid)
	FY_EXPORT;
/*
 * The PID that @pidfd names in the PID namespace of this process. -ESRCH when
 * the process has exited or is not visible here.
 */
int fyai_pidfd_pid(int pidfd, pid_t *pid)
	FY_EXPORT;
/* 0 while the process is alive, -ESRCH when it has exited. */
int fyai_pidfd_alive(int pidfd)
	FY_EXPORT;

#endif
