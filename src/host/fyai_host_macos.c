/*
 * fyai_host_macos.c - host primitives of macOS
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_host_backend.h"

#ifdef FYAI_HOST_BACKEND_MACOS
#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <unistd.h>
#include <util.h>

static ssize_t mac_executable(char *path, size_t capacity)
{
	char raw[PATH_MAX], resolved[PATH_MAX];
	uint32_t size = sizeof(raw);
	size_t length;
	int rc;

	rc = _NSGetExecutablePath(raw, &size);
	if (rc || !realpath(raw, resolved))
		return -1;
	length = strlen(resolved);
	if (length >= capacity) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(path, resolved, length + 1);
	return length;
}

static int mac_boot_id(char id[37])
{
	size_t size = 37;
	int rc;

	rc = sysctlbyname("kern.bootsessionuuid", id, &size, NULL, 0);
	if (rc)
		return -1;
	if (size != 37 || id[36]) {
		errno = EIO;
		return -1;
	}
	return 0;
}

static int mac_exec_self(const char *const argv[])
{
	char executable[PATH_MAX];
	uint32_t size = sizeof(executable);

	if (_NSGetExecutablePath(executable, &size)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return execv(executable, (char *const *)argv);
}

static int mac_openpty(int *master, int *slave)
{
	return openpty(master, slave, NULL, NULL, NULL);
}

static void mac_random(void *buf, size_t size)
{
	arc4random_buf(buf, size);
}

/* macOS takes the argument first, in the call and in the comparator. */
struct mac_sort {
	int (*compare)(const void *a, const void *b, void *arg);
	void *arg;
};

static int mac_sort_compare(void *context, const void *a, const void *b)
{
	struct mac_sort *sort = context;

	return sort->compare(a, b, sort->arg);
}

static void mac_sort(void *base, size_t count, size_t size,
		     int (*compare)(const void *a, const void *b, void *arg), void *arg)
{
	struct mac_sort sort = { compare, arg };

	qsort_r(base, count, size, &sort, mac_sort_compare);
}

static int mac_peer_uid(int fd, uid_t *uid)
{
	gid_t gid;

	return getpeereid(fd, uid, &gid) < 0 ? -errno : 0;
}

static int mac_peer_pid(int fd, pid_t *pid)
{
	socklen_t len = sizeof(*pid);

	return getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, pid, &len) < 0 ?
	       -errno : 0;
}

static int mac_process_info(pid_t pid, struct kinfo_proc *kp)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
	size_t len = sizeof(*kp);

	if (sysctl(mib, 4, kp, &len, NULL, 0) < 0)
		return -errno;
	/* sysctl returns zero bytes when @pid no longer exists. */
	return len == sizeof(*kp) ? 0 : -ESRCH;
}

static int mac_pid_parent(pid_t pid, pid_t *parent)
{
	struct kinfo_proc kp;
	int rc;

	rc = mac_process_info(pid, &kp);
	if (rc)
		return rc;
	*parent = kp.kp_eproc.e_ppid;
	return 0;
}

static int mac_process_exited(pid_t pid)
{
	struct kinfo_proc kp;
	int rc;

	rc = mac_process_info(pid, &kp);
	if (rc)
		return rc;
	return kp.kp_proc.p_stat == SZOMB;
}

const struct fyai_host_backend fyai_host_backend_macos = {
	.name = "macos",
	.exec_self = mac_exec_self,
	.executable = mac_executable,
	.boot_id = mac_boot_id,
	.random = mac_random,
	.openpty = mac_openpty,
	.sort = mac_sort,
	.peer_uid = mac_peer_uid,
	.peer_pid = mac_peer_pid,
	.pid_parent = mac_pid_parent,
	.process_exited = mac_process_exited,
	.open_url = "open",
};

#endif /* FYAI_HOST_BACKEND_MACOS */
