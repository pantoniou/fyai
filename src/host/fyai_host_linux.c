/*
 * fyai_host_linux.c - host primitives of Linux
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai_host_backend.h"
#include "fyai_proc.h"

#ifdef FYAI_HOST_BACKEND_LINUX
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "fyai_filc_compat.h"

#include <pty.h>

static int linux_close_range(unsigned int from, unsigned int to)
{
#if defined(SYS_close_range) && !defined(__FILC__)
	return syscall(SYS_close_range, from, to, 0U) ? -1 : 0;
#else
	(void)from;
	(void)to;
	errno = ENOSYS;
	return -1;
#endif
}

/* Check whether Linux reports @pid blocked reading descriptor 0. */
static bool linux_process_reads_stdin(pid_t pid)
{
	char path[64];
	char buf[256];
	long long nr = -1;
	long long fd = -1;
	ssize_t n;
	int f;

	snprintf(path, sizeof(path), "/proc/%ld/syscall", (long)pid);
	f = open(path, O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return false;
	n = read(f, buf, sizeof(buf) - 1);
	close(f);
	if (n <= 0)
		return false;
	buf[n] = 0;
	/* "running" for a process on a processor: it waits for nothing. */
	if (sscanf(buf, "%lld %llx", &nr, &fd) != 2)
		return false;
	return (nr == SYS_read || nr == SYS_readv) && fd == 0;
}

/* Return the offset of the state field in /proc/@pid/stat, or a negative errno. */
static int linux_process_stat(pid_t pid, char *buf, size_t size)
{
	char path[64];
	const char *p;
	ssize_t n;
	int f;

	snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
	f = open(path, O_RDONLY | O_CLOEXEC);
	if (f < 0)
		return errno == ENOENT ? -ESRCH : -errno;
	n = read(f, buf, size - 1);
	close(f);
	if (n <= 0)
		return -EIO;
	buf[n] = 0;
	/* comm field in (...) may contain spaces/parens; scan from last ')'. */
	p = strrchr(buf, ')');
	if (!p || p[1] != ' ' || !p[2])
		return -EIO;
	return p + 2 - buf;
}

/* Read /proc/@pid/stat field 22 (start time in clock ticks since boot). */
static int linux_process_start(pid_t pid, uint64_t *start)
{
	char buf[1024];
	const char *p;
	int i, rc;

	rc = linux_process_stat(pid, buf, sizeof(buf));
	if (rc < 0)
		return rc;
	p = buf + rc;
	for (i = 0; i < 20 && *p; i++) {
		while (*p == ' ')
			p++;
		if (i == 19)
			break;
		while (*p && *p != ' ')
			p++;
	}
	if (i != 19)
		return -EIO;
	*start = strtoull(p, NULL, 10);
	return 0;
}

static int linux_process_exited(pid_t pid)
{
	char buf[1024];
	int rc;

	rc = linux_process_stat(pid, buf, sizeof(buf));
	if (rc < 0)
		return rc;
	return buf[rc] == 'Z' || buf[rc] == 'X' || buf[rc] == 'x';
}

/* The children of @pid, into @out. Returns how many were read. */
static size_t linux_process_children(pid_t pid, pid_t *out, size_t max)
{
	char path[80];

	snprintf(path, sizeof(path), "/proc/%ld/task/%ld/children",
		 (long)pid, (long)pid);
	return fyai_proc_children_read(path, out, max);
}

static int linux_pipe(int fd[2])
{
	return pipe2(fd, O_CLOEXEC);
}

static int linux_seqpacket_pair(int fd[2])
{
	return socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fd);
}

/*
 * Return the executable path. If the binary was unlinked or replaced since
 * exec, readlink appends " (deleted)"; fall back to "/proc/self/exe", which
 * remains execable.
 */
static ssize_t linux_executable(char *path, size_t capacity)
{
	static const char deleted[] = " (deleted)";
	static const char self[] = "/proc/self/exe";
	ssize_t n = readlink(self, path, capacity);

	if (n >= (ssize_t)sizeof(deleted) - 1 &&
	    !memcmp(path + n - (sizeof(deleted) - 1), deleted, sizeof(deleted) - 1)) {
		if (capacity < sizeof(self))
			return -1;
		memcpy(path, self, sizeof(self) - 1);
		return sizeof(self) - 1;
	}
	return n;
}

static int linux_boot_id(char id[37])
{
	char text[37];
	ssize_t count;
	int fd, saved;

	fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	do {
		count = read(fd, text, sizeof(text));
	} while (count < 0 && errno == EINTR);
	saved = errno;
	close(fd);
	errno = saved;
	if (count != 37 || text[36] != '\n') {
		if (count >= 0)
			errno = EIO;
		return -1;
	}
	memcpy(id, text, 36);
	id[36] = '\0';
	return 0;
}

static int linux_exec_self(const char *const argv[])
{
	return execv("/proc/self/exe", (char *const *)argv);
}

/* The main thread stack is the [stack] line of /proc/self/maps. */
static bool linux_stack_bounds(uintptr_t *low, uintptr_t *high)
{
	char line[256];
	unsigned long lo, hi;
	bool found = false;
	FILE *fp;

	fp = fopen("/proc/self/maps", "r");
	if (!fp)
		return false;
	while (fgets(line, sizeof(line), fp)) {
		if (!strstr(line, "[stack]"))
			continue;
		if (sscanf(line, "%lx-%lx", &lo, &hi) == 2) {
			*low = lo;
			*high = hi;
			found = true;
		}
		break;
	}
	fclose(fp);
	return found;
}

static int linux_peer_uid(int fd, uid_t *uid)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return -errno;
	if (len != sizeof(cred))
		return -EIO;
	*uid = cred.uid;
	return 0;
}

static int linux_peer_pid(int fd, pid_t *pid)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return -errno;
	if (len != sizeof(cred) || cred.pid <= 0)
		return -EIO;
	*pid = cred.pid;
	return 0;
}

/* Read the parent PID of @pid from field 4 of /proc/<pid>/stat. */
static int linux_pid_parent(pid_t pid, pid_t *parent)
{
	char path[64], line[512], *p;
	long ppid;
	FILE *f;

	snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
	f = fopen(path, "re");
	if (!f)
		return -errno;
	p = fgets(line, sizeof(line), f);
	fclose(f);
	if (!p)
		return -EIO;
	/* comm may contain spaces and parentheses; anchor on the last ')'. */
	p = strrchr(line, ')');
	if (!p || sscanf(p + 1, " %*c %ld", &ppid) != 1 || ppid < 0)
		return -EIO;
	*parent = (pid_t)ppid;
	return 0;
}

static int linux_harden(const char **step)
{
	struct rlimit nocore = { 0, 0 };

	if (prctl(PR_SET_DUMPABLE, 0)) {
		*step = "make the process undumpable";
		return -1;
	}
	if (setrlimit(RLIMIT_CORE, &nocore)) {
		*step = "disable core dumps";
		return -1;
	}
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) {
		*step = "set no-new-privileges";
		return -1;
	}
	if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() == 1) {
		*step = NULL;
		errno = ESRCH;
		return -1;
	}
	return 0;
}

static int linux_openpty(int *master, int *slave)
{
	return openpty(master, slave, NULL, NULL, NULL);
}

static bool linux_mount_root(const char *path)
{
	struct statx sx;

	if (statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, 0, &sx) ||
	    !(sx.stx_attributes_mask & STATX_ATTR_MOUNT_ROOT))
		return true;
	return sx.stx_attributes & STATX_ATTR_MOUNT_ROOT;
}

static void linux_sort(void *base, size_t count, size_t size,
		       int (*compare)(const void *a, const void *b, void *arg), void *arg)
{
	qsort_r(base, count, size, compare, arg);
}

static int linux_dir_watch_open(void)
{
	return inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
}

static int linux_dir_watch_add(int fd, const char *dir)
{
	return inotify_add_watch(fd, dir, IN_CREATE | IN_MOVED_TO) < 0 ? -1 : 0;
}

const struct fyai_host_backend fyai_host_backend_linux = {
	.name = "linux",
	.close_range = linux_close_range,
	.process_reads_stdin = linux_process_reads_stdin,
	.process_children = linux_process_children,
	.process_start = linux_process_start,
	.process_exited = linux_process_exited,
	.pipe = linux_pipe,
	.exec_self = linux_exec_self,
	.executable = linux_executable,
	.boot_id = linux_boot_id,
	.seqpacket_pair = linux_seqpacket_pair,
	.stack_bounds = linux_stack_bounds,
	.peer_uid = linux_peer_uid,
	.peer_pid = linux_peer_pid,
	.pid_parent = linux_pid_parent,
	.harden = linux_harden,
	.mount_root = linux_mount_root,
	.openpty = linux_openpty,
	.dir_watch_open = linux_dir_watch_open,
	.dir_watch_add = linux_dir_watch_add,
	.sort = linux_sort,
	.open_url = "xdg-open",
	.isolation = true,
};

#endif /* FYAI_HOST_BACKEND_LINUX */
