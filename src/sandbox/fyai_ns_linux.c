/*
 * fyai_ns_linux.c - namespaces and mounts on Linux
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef __linux__

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/capability.h>
#include <linux/magic.h>
#include <linux/mount.h>
#include <linux/securebits.h>

#include <libfyaml/libfyaml-util.h>

#include "fyai_filc_compat.h"

#include "fyai_ns_linux.h"
#include "fyai_path.h"

static int view_write_file(const char *path, const char *value)
{
	int fd, rc = 0, saved;
	ssize_t written;
	size_t length = strlen(value);

	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	written = write(fd, value, length);
	if (written != (ssize_t)length) {
		if (written >= 0)
			errno = EIO;
		rc = -1;
	}
	saved = errno;
	close(fd);
	errno = saved;
	return rc;
}

int view_namespace(bool pid_namespace)
{
	/* The identity must be read before unshare() maps it to the overflow ID. */
	uid_t uid = getuid();
	gid_t gid = getgid();
	int rc;

	int flags = CLONE_NEWUSER | CLONE_NEWNS;

#ifndef __FILC__
	/* Fil-C creates the PID namespace in view_clone_init(). */
	if (pid_namespace)
		flags |= CLONE_NEWPID;
#else
	(void)pid_namespace;
#endif
	rc = unshare(flags);
	if (rc)
		return -1;
	rc = view_write_file("/proc/self/setgroups", "deny\n");
	if (rc)
		return -1;
	rc = view_write_file("/proc/self/uid_map",
			     fy_sprintfa("%u %u 1\n", uid, uid));
	if (rc)
		return -1;
	rc = view_write_file("/proc/self/gid_map",
			     fy_sprintfa("%u %u 1\n", gid, gid));
	if (rc)
		return -1;
	return mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
}

/*
 * Create the init of the PID namespace. After unshare(CLONE_NEWPID) the kernel
 * refuses thread creation in the caller, which the Fil-C collector needs.
 * Under Fil-C, a fork-style clone() puts only the child in the new namespace.
 */
pid_t view_clone_init(void)
{
#ifdef __FILC__
	return (pid_t)syscall(SYS_clone, SIGCHLD | CLONE_NEWPID, 0, 0, 0, 0);
#else
	return fork();
#endif
}

bool linux_namespace_usable(void)
{
	pid_t child, waited;
	int status;

	child = fork();
	if (child < 0)
		return false;
	if (!child)
		_exit(view_namespace(true) ? 1 : 0);
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	return waited == child && WIFEXITED(status) && !WEXITSTATUS(status);
}

/*
 * Probe the namespaces of linux_hide() in a child, which owns the
 * namespaces it makes.
 */
bool linux_hide_usable(void)
{
	pid_t child, waited;
	int status;

	child = fork();
	if (child < 0)
		return false;
	if (!child)
		_exit(view_namespace(true) ? 1 : 0);
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	return waited == child && WIFEXITED(status) && !WEXITSTATUS(status);
}

/* Cover one path: a directory by an empty mount, a file by /dev/null. */
static int view_hide_one(const char *path)
{
	struct stat st;
	unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
	int rc;

	rc = stat(path, &st);
	if (rc)
		return errno == ENOENT ? 0 : -1;
	if (S_ISDIR(st.st_mode))
		rc = mount("tmpfs", path, "tmpfs", flags, "mode=0000,size=4k");
	else
		rc = mount("/dev/null", path, NULL, MS_BIND, NULL);
	if (rc)
		return -1;
	return mount(NULL, path, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | flags, NULL);
}

/* Bind the host path that @fd holds back to @path, in the tmpfs above it. */
static int view_reveal_one(int fd, const char *path, bool readonly)
{
	struct mount_attr attr = { .attr_set = MOUNT_ATTR_RDONLY };
	char source[64], dir[PATH_MAX];
	struct stat st;
	char *slash;
	int target;

	if (fstat(fd, &st) || strlen(path) >= sizeof(dir))
		return -1;
	strcpy(dir, path);
	slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = '\0';
		if (fyai_mkdir_p(dir))
			return -1;
	}
	if (S_ISDIR(st.st_mode)) {
		if (mkdir(path, 0700) && errno != EEXIST)
			return -1;
	} else {
		target = open(path, O_RDONLY | O_CREAT | O_CLOEXEC, 0600);
		if (target < 0)
			return -1;
		close(target);
	}
	snprintf(source, sizeof(source), "/proc/self/fd/%d", fd);
	if (mount(source, path, NULL, MS_BIND | MS_REC, NULL))
		return -1;
	if (!readonly)
		return 0;
	return syscall(SYS_mount_setattr, AT_FDCWD, path, AT_RECURSIVE, &attr, sizeof(attr));
}

int view_mount_tmpfs(const struct fyai_sandbox_path *paths, size_t n, const char *scratch)
{
	int fd[n ? n : 1];
	int rc = 0;
	char cwd[PATH_MAX];
	char options[64];
	unsigned long long size;
	unsigned long flags;
	size_t i;
	bool readonly;

	if (!n)
		return 0;
	if (!scratch && !getcwd(cwd, sizeof(cwd)))
		return -1;
	/* Hold what is revealed before a tmpfs hides it. */
	for (i = 0; i < n; i++) {
		fd[i] = paths[i].reveal ? open(paths[i].path, O_PATH | O_CLOEXEC) : -1;
		if (paths[i].reveal && fd[i] < 0)
			rc = -1;
	}
	for (i = 0; !rc && i < n; i++) {
		if (paths[i].reveal)
			continue;
		readonly = paths[i].mode == FYAI_SB_RO;
		flags = MS_NOSUID | MS_NODEV | MS_NOEXEC | (readonly ? MS_RDONLY : 0);
		size = paths[i].size_bytes;
		if (!size)
			size = scratch && !strcmp(scratch, paths[i].path) ?
				FYAI_VIEW_SCRATCH_SIZE : FYAI_TMPFS_SIZE;
		snprintf(options, sizeof(options), "mode=%s,size=%llu", readonly ? "0555" : "1777", size);
		if (mount("fyai-private-tmpfs", paths[i].path, "tmpfs", flags, options))
			rc = -1;
	}
	for (i = 0; i < n; i++) {
		if (fd[i] < 0)
			continue;
		if (!rc)
			rc = view_reveal_one(fd[i], paths[i].path, paths[i].mode == FYAI_SB_RO);
		close(fd[i]);
	}
	if (rc)
		return -1;
	/* Do not retain a working directory below a covered mount. */
	return scratch ? 0 : chdir(cwd);
}

static bool view_private_tmpfs(uint64_t mount_id)
{
	FILE *file;
	char *line = NULL;
	size_t capacity = 0;
	bool found = false;

	file = fopen("/proc/self/mountinfo", "re");
	if (!file)
		return false;
	while (getline(&line, &capacity, file) >= 0) {
		if (strtoull(line, NULL, 10) != mount_id)
			continue;
		found = strstr(line, " - tmpfs fyai-private-tmpfs ") != NULL;
		break;
	}
	free(line);
	fclose(file);
	return found;
}

bool linux_tmpfs_ready(const struct fyai_sandbox_path *paths, size_t n, bool view)
{
	struct statx sx;
	struct statfs fs;
	size_t i;

	for (i = 0; i < n; i++) {
		if (paths[i].reveal)
			continue;
		/* Later calls can share a mount that already contains runtime files. */
		if (statx(AT_FDCWD, paths[i].path, 0, STATX_MNT_ID, &sx) ||
		    !(sx.stx_attributes & STATX_ATTR_MOUNT_ROOT) ||
		    statfs(paths[i].path, &fs) || fs.f_type != TMPFS_MAGIC ||
		    !!(fs.f_flags & ST_RDONLY) != (paths[i].mode == FYAI_SB_RO) ||
		    (view && (!(sx.stx_mask & STATX_MNT_ID) || !view_private_tmpfs(sx.stx_mnt_id))))
			return false;
	}
	return true;
}

/* The exit status that a wait status stands for, as a shell reports it. */
static int view_wait_status(pid_t waited, int status)
{
	return waited < 0	? 127 :
	       WIFEXITED(status) ? WEXITSTATUS(status) :
				   128 + WTERMSIG(status);
}

/*
 * The init of the PID namespace: it runs the program as its only child, reaps
 * what the program leaves, and ends with its status. When the namespace ends,
 * the kernel ends every process in it. Never returns.
 */
static void view_pid_init(pid_t program)
{
	int status;
	pid_t waited;

	for (;;) {
		waited = waitpid(-1, &status, 0);
		if (waited == program)
			_exit(view_wait_status(waited, status));
		if (waited < 0 && errno != EINTR)
			_exit(127);
	}
}

/* The magic number of overlayfs, as statfs() reports it. */
#define VIEW_OVERLAY_MAGIC 0x794c7630

/* Whether the target shows the mount already: a scope shares one namespace. */
static bool view_mount_exists(const struct fyai_sandbox_mount *m)
{
	struct stat source, target;
	struct statvfs vfs;
	struct statfs fs;
	struct statx sx;

	if (m->kind == FYAI_MOUNT_OVERLAY)
		return !statfs(m->target, &fs) && fs.f_type == VIEW_OVERLAY_MAGIC;
	if (!strcmp(m->source, m->target)) {
		/* A bind onto itself: the path is a mount of its own, read-only when asked. */
		if (statx(AT_FDCWD, m->target, 0, 0, &sx) ||
		    !(sx.stx_attributes & STATX_ATTR_MOUNT_ROOT))
			return false;
		return !m->readonly || (!statvfs(m->target, &vfs) && (vfs.f_flag & ST_RDONLY));
	}
	return !stat(m->source, &source) && !stat(m->target, &target) &&
	       source.st_dev == target.st_dev && source.st_ino == target.st_ino;
}

static int view_mount_one(const struct fyai_sandbox_mount *m)
{
	char options[3 * PATH_MAX + 128];
	unsigned long flags = MS_NOSUID | MS_NODEV;
	struct statvfs vfs;
	int len;

	if (view_mount_exists(m))
		return 0;
	if (m->kind == FYAI_MOUNT_OVERLAY) {
		len = snprintf(options, sizeof(options),
			       "lowerdir=%s,upperdir=%s,workdir=%s,userxattr,index=off,"
			       "redirect_dir=nofollow,metacopy=off", m->source, m->upper,
			       m->work);
		if (len < 0 || (size_t)len >= sizeof(options))
			return -1;
		return mount("overlay", m->target, "overlay", flags, options);
	}
	/* The mounts below a directory go with it. */
	if (mount(m->source, m->target, NULL, MS_BIND | MS_REC, NULL))
		return -1;
	if (!m->readonly)
		return 0;
	/* A remount in a user namespace must keep the flags that the mount has. */
	if (statvfs(m->target, &vfs))
		return -1;
	flags = MS_REMOUNT | MS_BIND | MS_RDONLY;
	if (vfs.f_flag & ST_NOSUID)
		flags |= MS_NOSUID;
	if (vfs.f_flag & ST_NODEV)
		flags |= MS_NODEV;
	if (vfs.f_flag & ST_NOEXEC)
		flags |= MS_NOEXEC;
	if (vfs.f_flag & ST_NOATIME)
		flags |= MS_NOATIME;
	if (vfs.f_flag & ST_NODIRATIME)
		flags |= MS_NODIRATIME;
	if (vfs.f_flag & ST_RELATIME)
		flags |= MS_RELATIME;
	return mount(NULL, m->target, NULL, flags, NULL);
}

int linux_mounts(const struct fyai_sandbox_mount *mounts, size_t n, bool late)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (mounts[i].late == late && view_mount_one(&mounts[i]))
			return -1;
	return 0;
}

static void (*view_parent_exit)(void *arg);
static void *view_parent_exit_arg;
static pid_t view_parent_exit_pid;

void linux_on_parent_exit(void (*fn)(void *arg), void *arg)
{
	view_parent_exit = fn;
	view_parent_exit_arg = arg;
	view_parent_exit_pid = getpid();
}

int linux_outer(void)
{
	pid_t child, waited;
	int status;

	/* A child that forked after the registration is not the process that waits. */
	if (!view_parent_exit || view_parent_exit_pid != getpid())
		return 0;
	child = fork();
	if (child < 0)
		return -1;
	if (!child) {
		view_parent_exit = NULL;
		return 0;
	}
	do {
		waited = waitpid(child, &status, 0);
	} while (waited < 0 && errno == EINTR);
	view_parent_exit(view_parent_exit_arg);
	_exit(view_wait_status(waited, status));
}

int linux_hide(const char *const *paths, size_t n,
		     const struct fyai_sandbox_mount *mounts, size_t mounts_n, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n)
{
	pid_t child, program, waited;
	int status;
	size_t i;
	int rc;

	if (linux_outer())
		return -1;
	rc = view_namespace(true);
	if (rc)
		return -1;
	for (i = 0; i < n; i++)
		if (view_hide_one(paths[i]))
			return -1;
	if (linux_mounts(mounts, mounts_n, false))
		return -1;
	/*
	 * The processes of the tool are the children of this one, in a PID
	 * namespace where this process and its parent do not exist. This process
	 * waits for the init of the namespace and ends with its status, so the
	 * caller sees one child, as it did.
	 */
	child = view_clone_init();
	if (child < 0)
		return -1;
	if (child) {
		do {
			waited = waitpid(child, &status, 0);
		} while (waited < 0 && errno == EINTR);
		_exit(view_wait_status(waited, status));
	}
	/* The namespace ends with this process, and so do the programs in it. */
	if (prctl(PR_SET_PDEATHSIG, SIGKILL))
		_exit(127);
	/*
	 * The host procfs lists the processes of the host. A tool that cannot mount
	 * its own, because a container masks /proc, keeps the host one: the
	 * confinement of the process still holds.
	 */
	rc = mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	if (rc && tmpfs_n)
		return -1;
	if (linux_mounts(mounts, mounts_n, true))
		_exit(127);
	if (view_mount_tmpfs(tmpfs, tmpfs_n, NULL))
		return -1;
	program = fork();
	if (program < 0)
		_exit(127);
	if (program)
		view_pid_init(program);
	return view_drop_capabilities();
}

/* Time that the init of a scope gives its processes to end after SIGTERM. */
static long view_holder_grace_ms = 2000;

void linux_set_grace(long ms)
{
	view_holder_grace_ms = ms;
}

/*
 * Reap the zombies of the PID namespace, and say whether any process but this
 * one is left in it. A process that a tool started has a parent outside the
 * namespace, so wait() alone does not see it: the procfs of the namespace does.
 */
static bool view_holder_children(void)
{
	struct dirent *de;
	DIR *dir;
	bool alive = false;

	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	dir = opendir("/proc");
	if (!dir)
		return false;
	while ((de = readdir(dir))) {
		if (de->d_name[0] < '1' || de->d_name[0] > '9' ||
		    !strcmp(de->d_name, "1"))
			continue;
		alive = true;
		break;
	}
	closedir(dir);
	return alive;
}

/*
 * The init of a scope. It reaps what the processes of the namespace leave,
 * and waits for the pipe to end. Then it asks the processes to stop, gives them
 * a grace time, and ends them. Never returns.
 */
static void view_holder_init(int hold)
{
	struct signalfd_siginfo si;
	struct pollfd fds[2];
	sigset_t set;
	char buf[64];
	ssize_t got;
	int sfd, left;

	sigemptyset(&set);
	sigaddset(&set, SIGCHLD);
	if (sigprocmask(SIG_BLOCK, &set, NULL))
		_exit(127);
	sfd = signalfd(-1, &set, SFD_CLOEXEC);
	if (sfd < 0)
		_exit(127);
	fds[0].fd = hold;
	fds[0].events = POLLIN;
	fds[1].fd = sfd;
	fds[1].events = POLLIN;
	for (;;) {
		if (poll(fds, 2, -1) < 0 && errno != EINTR)
			_exit(127);
		if (fds[1].revents & POLLIN) {
			if (read(sfd, &si, sizeof(si)) < 0 && errno != EAGAIN)
				_exit(127);
			(void)view_holder_children();
		}
		if (!(fds[0].revents & (POLLIN | POLLHUP | POLLERR)))
			continue;
		got = read(hold, buf, sizeof(buf));
		if (got < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (got > 0)
			continue;
		break;
	}
	/* The owner is gone: stop the processes, then end them. */
	/*
	 * kill(-1) reaches every process that this one may signal. Only the init
	 * of a PID namespace of its own may send it: anywhere else it is every
	 * process of the user, the desktop with them.
	 */
	if (getpid() != 1)
		_exit(127);
	(void)kill(-1, SIGTERM);
	for (left = view_holder_grace_ms; left > 0; left -= 20) {
		if (!view_holder_children())
			_exit(0);
		(void)poll(NULL, 0, 20);
	}
	(void)kill(-1, SIGKILL);
	_exit(0);
}

int linux_holder(const char *const *paths, size_t n, int hold,
		       int owner, pid_t *waiter, pid_t *init, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n)
{
	pid_t first, second, waited;
	int report[2], ready[2], status, rc;
	char byte = 0;
	size_t i;

	if (pipe2(report, O_CLOEXEC))
		return -1;
	first = fork();
	if (first < 0) {
		close(report[0]);
		close(report[1]);
		return -1;
	}
	if (!first) {
		close(report[0]);
		/* The holder must not keep the pipe that ends it: it ends when the owner closes it. */
		close(owner);
		/* The terminal sends no signal to the scope: it has a group of its own. */
		(void)setpgid(0, 0);
		if (prctl(PR_SET_PDEATHSIG, SIGKILL))
			_exit(127);
		if (view_namespace(true))
			_exit(127);
		for (i = 0; i < n; i++)
			if (view_hide_one(paths[i]))
				_exit(127);
		if (pipe2(ready, O_CLOEXEC))
			_exit(127);
		second = view_clone_init();
		if (second < 0)
			_exit(127);
		if (!second) {
			close(ready[0]);
			close(report[1]);
			if (prctl(PR_SET_PDEATHSIG, SIGKILL))
				_exit(127);
			rc = mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
			if (tmpfs_n && (rc || chdir("/") || view_mount_tmpfs(tmpfs, tmpfs_n, NULL)))
				_exit(127);
			if (write(ready[1], &byte, 1) != 1)
				_exit(127);
			close(ready[1]);
			view_holder_init(hold);
		}
		/* Do not publish the namespace until the init has set up its mounts. */
		close(ready[1]);
		do {
			rc = (int)read(ready[0], &byte, 1);
		} while (rc < 0 && errno == EINTR);
		close(ready[0]);
		if (rc != 1)
			_exit(127);
		/* The pid that the owner joins, as the owner names it. */
		if (write(report[1], &second, sizeof(second)) != sizeof(second))
			_exit(127);
		close(report[1]);
		do {
			waited = waitpid(second, &status, 0);
		} while (waited < 0 && errno == EINTR);
		_exit(view_wait_status(waited, status));
	}
	close(report[1]);
	do {
		rc = (int)read(report[0], &second, sizeof(second));
	} while (rc < 0 && errno == EINTR);
	close(report[0]);
	if (rc != (int)sizeof(second) || second <= 0) {
		(void)waitpid(first, NULL, 0);
		errno = EPERM;
		return -1;
	}
	*waiter = first;
	*init = second;
	return 0;
}

int linux_drop_capabilities(void)
{
	return view_drop_capabilities();
}

int view_drop_capabilities(void)
{
	struct __user_cap_header_struct header = { .version = _LINUX_CAPABILITY_VERSION_3 };
	struct __user_cap_data_struct data[2] = { 0 };
	int cap, rc;

	rc = prctl(PR_SET_SECUREBITS, SECBIT_NOROOT | SECBIT_NOROOT_LOCKED);
	if (rc)
		return -1;
	for (cap = 0; cap <= CAP_LAST_CAP; cap++) {
		rc = prctl(PR_CAPBSET_DROP, cap);
		if (rc)
			return -1;
	}
	return syscall(SYS_capset, &header, data);
}

#endif /* __linux__ */
