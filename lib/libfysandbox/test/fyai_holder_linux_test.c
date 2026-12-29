/*
 * fyai_holder_linux_test.c - the holder of a scope, late mounts, tmpfs and the
 *                            steps of the namespaces
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <linux/filter.h>
#include <linux/sched.h>
#include <linux/seccomp.h>

#include "fyai_cover.h"
#include "fyai_ns.h"
#include "fysandbox_test.h"

FYAI_TEST_ENTRY(holder, late_and_kept_mounts, holder_mounts)
FYAI_TEST_ENTRY(holder, tmpfs_kinds, holder_tmpfs_kinds)
FYAI_TEST_ENTRY(holder, unshare_and_drop, holder_unshare_drop)
FYAI_TEST_ENTRY(holder, parent_exit, holder_parent_exit)
FYAI_TEST_ENTRY(holder, scope_grace, holder_scope_grace)
FYAI_TEST_ENTRY(holder, members, holder_members)
FYAI_TEST_ENTRY(holder, tmpfs_identity, holder_tmpfs_identity)
FYAI_TEST_ENTRY(holder, many_retired, holder_retired)
FYAI_TEST_ENTRY(holder, without_userns, holder_without_userns)

struct hbox {
	char base[PATH_MAX];
	struct fyai_cover *cover;
	pid_t holder;
};

static bool hbox_open(struct hbox *b)
{
	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return false;
	}
	return sbx_base(b->base, sizeof(b->base));
}

static struct fyai_cover *new_cover(void)
{
	const struct fyai_cover_vars none = {};
	struct fyai_cover *cover = fyai_cover_create();

	FYAI_TCHECK(cover);
	fyai_cover_init(cover, &none, &none);
	return cover;
}

static void child_mounts(void *arg)
{
	struct hbox *b = arg;
	char src[PATH_MAX], file[PATH_MAX], target[PATH_MAX], self[PATH_MAX];
	char onto[PATH_MAX];
	struct fyai_sandbox_mount m[] = {
		/* A file over a file of procfs stands only when it is made late. */
		{ .source = file, .target = "/proc/version", .late = true },
		{ .source = src, .target = target },
		{ .source = self, .target = self, .readonly = true },
		{ .source = file, .target = onto },
	};
	struct statvfs vfs;

	fyai_test_path(src, sizeof(src), "%s/src", b->base);
	fyai_test_path(file, sizeof(file), "%s/file", b->base);
	fyai_test_path(target, sizeof(target), "%s/target", b->base);
	fyai_test_path(self, sizeof(self), "%s/self", b->base);
	fyai_test_path(onto, sizeof(onto), "%s/onto", b->base);
	FYAI_TCHECK(!fyai_ns_unshare(false));
	FYAI_TCHECK(!fyai_ns_mounts(m, 4, false));
	FYAI_TCHECK(sbx_reads(b->base, "onto", "new"));
	FYAI_TCHECK(sbx_open(b->base, "self/file", O_WRONLY) == EROFS);
	FYAI_TCHECK(!statvfs(self, &vfs) && (vfs.f_flag & ST_RDONLY));
	FYAI_TCHECK(!sbx_open(b->base, "target/made", O_WRONLY | O_CREAT));
	/* The late one waits for its turn. */
	FYAI_TCHECK(!sbx_reads(b->base, "../../../../../../../../proc/version",
			       "new"));
	/* A mount that exists is kept: one unmount takes each away. */
	FYAI_TCHECK(!fyai_ns_mounts(m, 4, false));
	FYAI_TCHECK(!umount2(target, 0));
	FYAI_TCHECK(umount2(target, 0) == -1 && errno == EINVAL);
	FYAI_TCHECK(!umount2(self, 0));
	FYAI_TCHECK(umount2(self, 0) == -1 && errno == EINVAL);
	FYAI_TCHECK(!umount2(onto, 0));
	FYAI_TCHECK(umount2(onto, 0) == -1 && errno == EINVAL);
	FYAI_TCHECK(!fyai_ns_mounts(m, 1, true));
	FYAI_TCHECK(!fyai_ns_mounts(m, 1, true));
	FYAI_TCHECK(!umount2("/proc/version", 0));
	FYAI_TCHECK(umount2("/proc/version", 0) == -1);
	/* A source that is not there fails the call. */
	fyai_test_path(src, sizeof(src), "%s/none", b->base);
	FYAI_TCHECK(fyai_ns_mounts(m + 1, 1, false) == -1 && errno == ENOENT);
}

static void child_late_hide(void *arg)
{
	struct hbox *b = arg;
	char file[PATH_MAX], buf[8] = "";
	const struct fyai_sandbox_mount m = {
		.source = file, .target = "/proc/version", .late = true,
	};
	int fd;

	fyai_test_path(file, sizeof(file), "%s/file", b->base);
	FYAI_TCHECK(!fyai_ns_hide(NULL, 0, &m, 1, NULL, 0, NULL));
	fd = open("/proc/version", O_RDONLY);
	FYAI_TCHECK(fd >= 0 && read(fd, buf, sizeof(buf) - 1) == 3);
	close(fd);
	FYAI_TCHECK(!strcmp(buf, "new"));
}

int holder_mounts(void)
{
	struct hbox b = {};

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "src", NULL);
	sbx_make(b.base, "target", NULL);
	sbx_make(b.base, "self", NULL);
	sbx_make(b.base, "self/file", "data");
	sbx_make(b.base, "file", "new");
	sbx_make(b.base, "onto", "old");
	FYAI_TCHECK(!sbx_run(child_mounts, &b));
	FYAI_TCHECK(!sbx_run(child_late_hide, &b));
	FYAI_TCHECK(sbx_reads(b.base, "onto", "old"));
	return 0;
}

static void child_tmpfs_kinds(void *arg)
{
	struct hbox *b = arg;
	char ro[PATH_MAX], rw[PATH_MAX], keep[PATH_MAX], note[PATH_MAX];
	const struct fyai_sandbox_path t[] = {
		{ .path = ro, .mode = FYAI_SB_RO },
		{ .path = rw, .mode = FYAI_SB_RW },
		{ .path = keep, .mode = FYAI_SB_RW, .reveal = true },
		{ .path = note, .mode = FYAI_SB_RO, .reveal = true },
	};
	struct fyai_sandbox_path wrong = { .path = ro, .mode = FYAI_SB_RW };
	struct statvfs vfs;
	struct stat st;

	fyai_test_path(ro, sizeof(ro), "%s/ro", b->base);
	fyai_test_path(rw, sizeof(rw), "%s/rw", b->base);
	fyai_test_path(keep, sizeof(keep), "%s/rw/deep/keep", b->base);
	fyai_test_path(note, sizeof(note), "%s/rw/note", b->base);
	FYAI_TCHECK(!fyai_ns_unshare(false));
	FYAI_TCHECK(!fyai_ns_mount_tmpfs(NULL, 0, NULL));
	FYAI_TCHECK(!fyai_ns_mount_tmpfs(t, 4, NULL));
	FYAI_TCHECK(fyai_ns_tmpfs_ready(t, 4, false));
	FYAI_TCHECK(fyai_ns_tmpfs_ready(t, 4, true));
	FYAI_TCHECK(!fyai_ns_tmpfs_ready(&wrong, 1, false));
	FYAI_TCHECK(sbx_open(b->base, "ro/old", O_RDONLY) == ENOENT);
	FYAI_TCHECK(sbx_open(b->base, "ro/new", O_WRONLY | O_CREAT) == EROFS);
	FYAI_TCHECK(!stat(ro, &st) && (st.st_mode & 07777) == 0555);
	FYAI_TCHECK(!stat(rw, &st) && (st.st_mode & 07777) == 01777);
	FYAI_TCHECK(!statvfs(rw, &vfs) &&
		    (unsigned long long)vfs.f_blocks * vfs.f_frsize ==
		    FYAI_TMPFS_SIZE);
	FYAI_TCHECK(vfs.f_flag & ST_NOEXEC);
	/* A revealed directory and file, the file read-only. */
	FYAI_TCHECK(sbx_reads(b->base, "rw/deep/keep/file", "data"));
	FYAI_TCHECK(!sbx_open(b->base, "rw/deep/keep/file", O_WRONLY));
	FYAI_TCHECK(sbx_reads(b->base, "rw/note", "note"));
	FYAI_TCHECK(sbx_open(b->base, "rw/note", O_WRONLY) == EROFS);
}

/* The scratch of a view gets the larger default size. */
static void child_tmpfs_scratch(void *arg)
{
	struct hbox *b = arg;
	char rw[PATH_MAX];
	const struct fyai_sandbox_path t = { .path = rw };
	const struct fyai_sandbox_path gone = { .path = "/nonexistent-fyai",
						.reveal = true };
	struct statvfs vfs;

	fyai_test_path(rw, sizeof(rw), "%s/rw", b->base);
	FYAI_TCHECK(!fyai_ns_unshare(false));
	FYAI_TCHECK(fyai_ns_mount_tmpfs(&gone, 1, NULL) == -1);
	FYAI_TCHECK(!fyai_ns_mount_tmpfs(&t, 1, rw));
	FYAI_TCHECK(!statvfs(rw, &vfs) &&
		    (unsigned long long)vfs.f_blocks * vfs.f_frsize ==
		    FYAI_VIEW_SCRATCH_SIZE);
}

/* A tmpfs that the view did not make is not its private one. */
static void child_tmpfs_foreign(void *arg)
{
	struct hbox *b = arg;
	char rw[PATH_MAX];
	const struct fyai_sandbox_path t = { .path = rw };

	fyai_test_path(rw, sizeof(rw), "%s/rw", b->base);
	FYAI_TCHECK(!fyai_ns_unshare(false));
	FYAI_TCHECK(!mount("other", rw, "tmpfs", 0, NULL));
	FYAI_TCHECK(fyai_ns_tmpfs_ready(&t, 1, false));
	FYAI_TCHECK(!fyai_ns_tmpfs_ready(&t, 1, true));
}

int holder_tmpfs_kinds(void)
{
	struct hbox b = {};

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "ro", NULL);
	sbx_make(b.base, "ro/old", "data");
	sbx_make(b.base, "rw", NULL);
	sbx_make(b.base, "rw/deep", NULL);
	sbx_make(b.base, "rw/deep/keep", NULL);
	sbx_make(b.base, "rw/deep/keep/file", "data");
	sbx_make(b.base, "rw/note", "note");
	FYAI_TCHECK(!sbx_run(child_tmpfs_kinds, &b));
	FYAI_TCHECK(!sbx_run(child_tmpfs_scratch, &b));
	FYAI_TCHECK(!sbx_run(child_tmpfs_foreign, &b));
	FYAI_TCHECK(sbx_reads(b.base, "ro/old", "data"));
	return 0;
}

static void child_unshare_drop(void *arg)
{
	struct hbox *b = arg;
	char dir[PATH_MAX];
	uid_t uid = getuid();
	pid_t pid;
	int status;

	fyai_test_path(dir, sizeof(dir), "%s/dir", b->base);
	FYAI_TCHECK(!fyai_ns_unshare(true));
	FYAI_TCHECK(getuid() == uid);
	pid = fyai_ns_clone_init();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		/* The first process of the new PID namespace. */
		FYAI_TCHECK(getpid() == 1);
		FYAI_TCHECK(!mount("tmpfs", dir, "tmpfs", 0, NULL));
		FYAI_TCHECK(!fyai_ns_drop_capabilities());
		FYAI_TCHECK(umount2(dir, 0) == -1 && errno == EPERM);
		FYAI_TCHECK(mount("tmpfs", dir, "tmpfs", 0, NULL) == -1 &&
			    errno == EPERM);
		fyai_test_coverage_flush();
		_exit(0);
	}
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
}

int holder_unshare_drop(void)
{
	struct hbox b = {};

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "dir", NULL);
	FYAI_TCHECK(fyai_ns_usable());
	FYAI_TCHECK(!sbx_run(child_unshare_drop, &b));
	return 0;
}

struct exit_note {
	char path[PATH_MAX];
	pid_t pid;
};

/* Runs outside the namespaces: it sees what the program's view hid. */
static void note_exit(void *arg)
{
	struct exit_note *n = arg;
	char text[64];
	int fd;

	fd = open(n->path, O_RDWR);
	if (fd < 0 || read(fd, text, sizeof(text)) != 3 ||
	    getpid() != n->pid || pwrite(fd, "ran", 3, 0) != 3)
		_exit(99);
	close(fd);
	fyai_test_coverage_flush();
}

static void child_parent_exit(void *arg)
{
	struct hbox *b = arg;
	struct exit_note n = {};
	const char *paths[] = { n.path };
	struct fyai_ns_exit parent_exit = {};
	pid_t pid;
	int status;

	fyai_test_path(n.path, sizeof(n.path), "%s/note", b->base);
	n.pid = getpid();
	fyai_ns_on_parent_exit(&parent_exit, note_exit, &n);
	/* A forked child is not the process that waits. */
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid)
		_exit(fyai_ns_outer(&parent_exit) || getppid() != n.pid);
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
	FYAI_TCHECK(!fyai_ns_hide(paths, 1, NULL, 0, NULL, 0,
				  &parent_exit));
	FYAI_TCHECK(!sbx_reads(b->base, "note", "old"));
	_exit(9);
}

int holder_parent_exit(void)
{
	struct hbox b = {};

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "note", "old");
	FYAI_TCHECK(sbx_run(child_parent_exit, &b) == 9);
	FYAI_TCHECK(sbx_reads(b.base, "note", "ran"));
	return 0;
}

/*
 * Join the holder of @b and leave a shell that ignores SIGTERM unless @obey,
 * and that says in a file that it got it.
 */
static void child_stay(void *arg)
{
	struct hbox *b = arg;
	char script[2 * PATH_MAX + 256];
	int fd[2], null;
	char byte;
	pid_t pid;

	FYAI_TCHECK(!fyai_cover_join(b->holder, NULL, 0, NULL, 0, NULL));
	fyai_test_path(script, sizeof(script),
		       "trap 'echo -n term > %s/got' TERM; echo >&7; exec 7>&-; "
		       "while :; do sleep 0.05; done", b->base);
	FYAI_TCHECK(!pipe(fd));
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		null = open("/dev/null", O_RDWR);
		dup2(fd[1], 7);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		execl("/bin/sh", "sh", "-c", script, (char *)NULL);
		_exit(127);
	}
	close(fd[1]);
	/* The trap stands. */
	FYAI_TCHECK(read(fd[0], &byte, 1) == 1);
}

/* The end of the pipe asks the processes to stop and then ends them. */
int holder_scope_grace(void)
{
	struct hbox b = {};
	char dir[PATH_MAX];
	const char *paths[] = { dir };
	int hold[2], status;
	pid_t waiter;

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "dir", NULL);
	sbx_make(b.base, "dir/key", "key");
	fyai_test_path(dir, sizeof(dir), "%s/dir", b.base);
	FYAI_TCHECK(!pipe2(hold, O_CLOEXEC));
	FYAI_TCHECK(!fyai_ns_holder(paths, 1, hold[0], hold[1], &waiter,
				    &b.holder, NULL, 0, 200));
	close(hold[0]);
	FYAI_TCHECK(waiter > 0 && b.holder > 0 && waiter != b.holder);
	FYAI_TCHECK(getpgid(waiter) == waiter);
	FYAI_TCHECK(!sbx_run(child_stay, &b));
	/* The holder stays while the pipe is open. */
	FYAI_TCHECK(!waitpid(waiter, &status, WNOHANG));
	close(hold[1]);
	FYAI_TCHECK(waitpid(waiter, &status, 0) == waiter);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
	FYAI_TCHECK(sbx_reads(b.base, "got", "term"));
	FYAI_TCHECK(sbx_reads(b.base, "dir/key", "key"));
	return 0;
}

int holder_members(void)
{
	struct hbox b = {};
	pid_t members[8];
	size_t n;

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	b.cover = new_cover();
	FYAI_TCHECK(!fyai_cover_members(b.cover, members, 8));
	FYAI_TCHECK(!fyai_cover_covers(b.cover, "/x"));
	fyai_cover_set_grace(b.cover, 100);
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &b.holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(!fyai_cover_members(b.cover, members, 8));
	FYAI_TCHECK(!sbx_run(child_stay, &b));
	FYAI_TCHECK(!sbx_run(child_stay, &(struct hbox){ .holder = b.holder,
							 .base = "/dev" }));
	n = fyai_cover_members(b.cover, members, 8);
	FYAI_TCHECK(n >= 2 && n <= 8);
	FYAI_TCHECK(members[0] != b.holder && members[1] != b.holder);
	FYAI_TCHECK(fyai_cover_members(b.cover, members, 1) == 1);
	FYAI_TCHECK(!fyai_cover_members(b.cover, members, 0));
	/* Destroy without a release: the pipe closes and the holder ends. */
	fyai_cover_destroy(b.cover);
	return 0;
}

struct join_box {
	struct hbox *b;
	const struct fyai_sandbox_mount *mount;
	const struct fyai_sandbox_path *tmpfs;
	size_t mount_n, tmpfs_n;
	int want;
};

static void child_join_with(void *arg)
{
	struct join_box *j = arg;
	int rc;

	errno = 0;
	rc = fyai_cover_join(j->b->holder, j->mount, j->mount_n, j->tmpfs,
			     j->tmpfs_n, NULL);
	if (j->want) {
		FYAI_TCHECK(rc == -1 && errno == j->want);
		return;
	}
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(sbx_reads(j->b->base, "dst/file", "data"));
	FYAI_TCHECK(sbx_open(j->b->base, "tmp/old", O_RDONLY) == ENOENT);
}

int holder_tmpfs_identity(void)
{
	struct hbox b = {};
	char tmp[PATH_MAX], src[PATH_MAX], dst[PATH_MAX], sub[PATH_MAX];
	struct fyai_sandbox_path t = { .path = tmp, .mode = FYAI_SB_RW };
	struct fyai_sandbox_path other = { .path = dst, .mode = FYAI_SB_RW };
	const struct fyai_sandbox_mount m = { .source = src, .target = dst };
	const struct fyai_sandbox_mount under = { .source = src, .target = sub };
	struct join_box j = { .b = &b, .mount = &m, .mount_n = 1,
			      .tmpfs = &t, .tmpfs_n = 1 };
	pid_t first, holder;

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "tmp", NULL);
	sbx_make(b.base, "tmp/old", "data");
	sbx_make(b.base, "src", NULL);
	sbx_make(b.base, "src/file", "data");
	sbx_make(b.base, "dst", NULL);
	fyai_test_path(tmp, sizeof(tmp), "%s/tmp", b.base);
	fyai_test_path(src, sizeof(src), "%s/src", b.base);
	fyai_test_path(dst, sizeof(dst), "%s/dst", b.base);
	fyai_test_path(sub, sizeof(sub), "%s/tmp/sub", b.base);
	b.cover = new_cover();
	fyai_cover_set_grace(b.cover, 100);
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &b.holder,
				      FYAI_COVER_START_SCOPE, &t, 1) ==
		    FYAI_COVER_BWRAP);
	first = b.holder;
	FYAI_TCHECK(!sbx_run(child_join_with, &j));
	/* A bind may not replace a required tmpfs, above or below it. */
	j.mount = &under;
	j.want = EINVAL;
	FYAI_TCHECK(!sbx_run(child_join_with, &j));
	/* A holder without the required tmpfs does not serve. */
	j.mount_n = 0;
	j.tmpfs = &other;
	j.want = EPERM;
	FYAI_TCHECK(!sbx_run(child_join_with, &j));
	/* The same list reuses the holder. */
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &holder,
				      FYAI_COVER_JOIN_ONLY, &t, 1) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(holder == first);
	/* Each difference of an entry asks for another holder. */
	t.size_bytes = 1 << 20;
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &holder,
				      FYAI_COVER_START_SCOPE, &t, 1) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(holder != first);
	first = holder;
	t.mode = FYAI_SB_RO;
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &holder,
				      FYAI_COVER_START_SCOPE, &t, 1) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(holder != first);
	first = holder;
	/* And so does no list at all. */
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0, &holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(holder != first);
	fyai_cover_release(b.cover);
	fyai_cover_drain(b.cover);
	fyai_cover_destroy(b.cover);
	return 0;
}

/* More released holders than the list keeps are all reaped. */
int holder_retired(void)
{
	struct hbox b = {};
	siginfo_t si = {};
	int i;

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	b.cover = new_cover();
	FYAI_TCHECK(!fyai_cover_reap(b.cover));
	fyai_cover_set_grace(b.cover, 1000);
	for (i = 0; i < 10; i++) {
		FYAI_TCHECK(fyai_cover_select(b.cover, "userns", NULL, 0,
					      &b.holder,
					      FYAI_COVER_START_SCOPE, NULL, 0) ==
			    FYAI_COVER_BWRAP);
		FYAI_TCHECK(!sbx_run(child_stay, &b));
		fyai_cover_release(b.cover);
	}
	/* The last one waits out its grace time. */
	FYAI_TCHECK(fyai_cover_reap(b.cover));
	fyai_cover_drain(b.cover);
	FYAI_TCHECK(!fyai_cover_reap(b.cover));
	FYAI_TCHECK(waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) == -1 &&
		    errno == ECHILD);
	fyai_cover_destroy(b.cover);
	return 0;
}

#if defined(__x86_64__) || defined(__aarch64__)
/* Make unshare() fail, and with @clone a clone() of a user namespace too. */
static void deny_userns(bool clone)
{
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			 offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_unshare, 5, 0),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 3),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			 offsetof(struct seccomp_data, args[0])),
		BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
			 clone ? CLONE_NEWUSER : 0, 2, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
	};
	struct sock_fprog prog = {
		.len = sizeof(filter) / sizeof(filter[0]), .filter = filter,
	};

	FYAI_TCHECK(!prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0));
	FYAI_TCHECK(!prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog));
}

/* A holder of bubblewrap with a cover of each kind and every tmpfs entry. */
static void bwrap_tmpfs(struct hbox *b)
{
	char dir[PATH_MAX], ro[PATH_MAX], rw[PATH_MAX], keep[PATH_MAX];
	char gone[PATH_MAX];
	const char *paths[] = { dir, gone };
	const struct fyai_sandbox_path t[] = {
		{ .path = ro, .mode = FYAI_SB_RO },
		{ .path = rw, .mode = FYAI_SB_RW, .size_bytes = 1 << 20 },
		{ .path = keep, .mode = FYAI_SB_RO, .reveal = true },
	};
	struct join_tmpfs {
		pid_t holder;
		const struct fyai_sandbox_path *t;
		const char *base;
	} j;
	pid_t holder;
	pid_t pid;
	int status;

	fyai_test_path(dir, sizeof(dir), "%s/dir", b->base);
	fyai_test_path(gone, sizeof(gone), "%s/gone", b->base);
	fyai_test_path(ro, sizeof(ro), "%s/ro", b->base);
	fyai_test_path(rw, sizeof(rw), "%s/rw", b->base);
	fyai_test_path(keep, sizeof(keep), "%s/rw/keep", b->base);
	FYAI_TCHECK(fyai_cover_select(b->cover, "bwrap", paths, 2, &holder,
				      FYAI_COVER_START_SCOPE, t, 3) ==
		    FYAI_COVER_BWRAP);
	j = (struct join_tmpfs){ holder, t, b->base };
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		FYAI_TCHECK(!fyai_cover_join(j.holder, NULL, 0, j.t, 3, NULL));
		FYAI_TCHECK(sbx_open(j.base, "dir/key", O_RDONLY) == ENOENT);
		FYAI_TCHECK(sbx_open(j.base, "ro/old", O_RDONLY) == ENOENT);
		FYAI_TCHECK(sbx_open(j.base, "ro/new",
				     O_WRONLY | O_CREAT) == EROFS);
		FYAI_TCHECK(sbx_open(j.base, "rw/old", O_RDONLY) == ENOENT);
		FYAI_TCHECK(!sbx_open(j.base, "rw/new", O_WRONLY | O_CREAT));
		FYAI_TCHECK(sbx_reads(j.base, "rw/keep/file", "data"));
		FYAI_TCHECK(sbx_open(j.base, "rw/keep/file",
				     O_WRONLY) == EROFS);
		fyai_test_coverage_flush();
		_exit(0);
	}
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
	FYAI_TCHECK(sbx_reads(b->base, "rw/old", "data"));
	fyai_cover_release(b->cover);
	fyai_cover_drain(b->cover);
}

/* No user namespace of its own: bubblewrap may still hold a cover. */
static void child_bwrap_only(void *arg)
{
	struct hbox *b = arg;
	char secret[PATH_MAX];
	const char *paths[] = { secret };
	bool userns = true, bwrap = false;
	pid_t holder;

	fyai_test_path(secret, sizeof(secret), "%s/secret", b->base);
	deny_userns(false);
	b->cover = new_cover();
	fyai_cover_probe(b->cover, &userns, &bwrap);
	FYAI_TCHECK(!userns);
	if (!bwrap)
		_exit(FYAI_TEST_SKIP);
	FYAI_TCHECK(!fyai_cover_holder(b->cover));
	FYAI_TCHECK(fyai_cover_select(b->cover, "userns", paths, 1, &holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_NONE);
	FYAI_TCHECK(fyai_cover_select(b->cover, "auto", paths, 1, &holder,
				      FYAI_COVER_JOIN_ONLY, NULL, 0) ==
		    FYAI_COVER_NONE);
	FYAI_TCHECK(fyai_cover_select(b->cover, NULL, paths, 1, &holder,
				      FYAI_COVER_START_CALL, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(holder > 0 && holder == fyai_cover_holder(b->cover));
	/* A probe with a live holder says so without a new one. */
	bwrap = false;
	fyai_cover_probe(b->cover, &userns, &bwrap);
	FYAI_TCHECK(!userns && bwrap);
	FYAI_TCHECK(fyai_cover_holder(b->cover) == holder);
	fyai_cover_release(b->cover);
	fyai_cover_drain(b->cover);
	bwrap_tmpfs(b);
	fyai_cover_destroy(b->cover);
}

/* Neither way: no cover, and the failure is not tried again. */
static void child_no_cover(void *arg)
{
	struct hbox *b = arg;
	bool userns = true, bwrap = true;
	pid_t holder = 1;

	deny_userns(true);
	b->cover = new_cover();
	fyai_cover_probe(b->cover, &userns, &bwrap);
	FYAI_TCHECK(!userns && !bwrap);
	bwrap = true;
	fyai_cover_probe(b->cover, &userns, &bwrap);
	FYAI_TCHECK(!userns && !bwrap);
	FYAI_TCHECK(fyai_cover_select(b->cover, "auto", NULL, 0, &holder,
				      FYAI_COVER_START_CALL, NULL, 0) ==
		    FYAI_COVER_NONE);
	FYAI_TCHECK(!holder && !fyai_cover_holder(b->cover));
	fyai_cover_destroy(b->cover);
}

int holder_without_userns(void)
{
	struct hbox b = {};
	int rc;

	if (!hbox_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "secret", "key");
	sbx_make(b.base, "dir", NULL);
	sbx_make(b.base, "dir/key", "key");
	sbx_make(b.base, "ro", NULL);
	sbx_make(b.base, "ro/old", "data");
	sbx_make(b.base, "rw", NULL);
	sbx_make(b.base, "rw/old", "data");
	sbx_make(b.base, "rw/keep", NULL);
	sbx_make(b.base, "rw/keep/file", "data");
	FYAI_TCHECK(!sbx_run(child_no_cover, &b));
	rc = sbx_run(child_bwrap_only, &b);
	if (rc == FYAI_TEST_SKIP) {
		printf("skip: bubblewrap cannot hold a cover here\n");
		return FYAI_TEST_SKIP;
	}
	FYAI_TCHECK(!rc);
	return 0;
}
#else
int holder_without_userns(void)
{
	printf("skip: no filter of this architecture\n");
	return FYAI_TEST_SKIP;
}
#endif
