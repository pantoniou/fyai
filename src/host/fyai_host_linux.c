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

#include "fyai_transport.h"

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

size_t fyai_host_children_read(const char *path, pid_t *out, size_t max)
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

/* The children of @pid, into @out. Returns how many were read. */
static size_t linux_process_children(pid_t pid, pid_t *out, size_t max)
{
	char path[80];

	snprintf(path, sizeof(path), "/proc/%ld/task/%ld/children",
		 (long)pid, (long)pid);
	return fyai_host_children_read(path, out, max);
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

static int linux_pidfd_open(pid_t pid)
{
	int fd = syscall(SYS_pidfd_open, pid, 0);

	return fd < 0 ? -errno : fd;
}

/*
 * The PID that a pidfd names in the PID namespace of this process. A process in
 * a descendant namespace has a PID here, so the registrar can be in a namespace
 * of its own. Return 0, -ESRCH when the process has exited or is not visible
 * here, or -EIO when the descriptor says nothing about a process.
 */
static int linux_pidfd_pid(int pidfd, pid_t *pid)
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

/* Return 0 when the process is alive, -ESRCH when it has exited. */
static int linux_pidfd_alive(int pidfd)
{
	int rc = syscall(SYS_pidfd_send_signal, pidfd, 0, NULL, 0);

	return rc < 0 ? -errno : 0;
}

/* Return 1 if @pid is in the subtree @root, 0 if not, or a negative errno. */
static int linux_in_cgroup(const char *root, pid_t pid)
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
static int linux_ns_ino(pid_t pid, int ns, uint64_t *ino)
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

static int linux_channel_prepare(int channel)
{
	int on = 1;

	if (setsockopt(channel, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) < 0)
		return -errno;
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

static int linux_memfd(const char *name, bool cloexec)
{
	return memfd_create(name, cloexec ? MFD_CLOEXEC : 0);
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
	.pidfd_open = linux_pidfd_open,
	.pidfd_pid = linux_pidfd_pid,
	.pidfd_alive = linux_pidfd_alive,
	.in_cgroup = linux_in_cgroup,
	.ns_ino = linux_ns_ino,
	.channel_prepare = linux_channel_prepare,
	.peer_uid = linux_peer_uid,
	.peer_pid = linux_peer_pid,
	.pid_parent = linux_pid_parent,
	.harden = linux_harden,
	.memfd = linux_memfd,
	.mount_root = linux_mount_root,
	.openpty = linux_openpty,
	.dir_watch_open = linux_dir_watch_open,
	.dir_watch_add = linux_dir_watch_add,
	.sort = linux_sort,
	.open_url = "xdg-open",
	.isolation = true,
};

#endif /* FYAI_HOST_BACKEND_LINUX */
