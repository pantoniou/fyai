/*
 * fyai_ns_linux_test.c - hidden paths and mounts in private namespaces
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <signal.h>
#include <sys/mount.h>

#include "fyai_ns.h"
#include "fysandbox_test.h"

FYAI_TEST_ENTRY(ns, hide, ns_hide)
FYAI_TEST_ENTRY(ns, exit_status, ns_exit_status)
FYAI_TEST_ENTRY(ns, binds, ns_binds)
FYAI_TEST_ENTRY(ns, overlay, ns_overlay)
FYAI_TEST_ENTRY(ns, tmpfs_and_reveal, ns_tmpfs_and_reveal)

struct ns_box {
	char base[PATH_MAX];
	pid_t outer;
};

static bool ns_open(struct ns_box *b)
{
	b->outer = getpid();
	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return false;
	}
	return sbx_base(b->base, sizeof(b->base));
}

static void child_hide(void *arg)
{
	struct ns_box *b = arg;
	char dir[PATH_MAX], file[PATH_MAX], gone[PATH_MAX], proc[64];
	const char *paths[] = { dir, file, gone };

	fyai_test_path(dir, sizeof(dir), "%s/dir", b->base);
	fyai_test_path(file, sizeof(file), "%s/file", b->base);
	fyai_test_path(gone, sizeof(gone), "%s/gone", b->base);
	/* A path that does not exist is skipped. */
	FYAI_TCHECK(!fyai_ns_hide(paths, 3, NULL, 0, NULL, 0, NULL));

	FYAI_TCHECK(sbx_open(b->base, "dir/key", O_RDONLY));
	FYAI_TCHECK(sbx_open(b->base, "dir/new", O_WRONLY | O_CREAT));
	FYAI_TCHECK(!sbx_reads(b->base, "file", "key"));
	FYAI_TCHECK(sbx_reads(b->base, "plain", "data"));
	/* The cover cannot be taken off. */
	FYAI_TCHECK(umount2(dir, MNT_DETACH) == -1 && errno == EPERM);
	FYAI_TCHECK(umount2(file, MNT_DETACH) == -1 && errno == EPERM);
	/* The processes of the host are not there. */
	snprintf(proc, sizeof(proc), "/proc/%d", (int)b->outer);
	FYAI_TCHECK(access(proc, F_OK) == -1);
}

int ns_hide(void)
{
	struct ns_box b;

	if (!ns_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "dir", NULL);
	sbx_make(b.base, "dir/key", "key");
	sbx_make(b.base, "file", "key");
	sbx_make(b.base, "plain", "data");
	FYAI_TCHECK(!sbx_run(child_hide, &b));
	FYAI_TCHECK(sbx_reads(b.base, "dir/key", "key"));
	FYAI_TCHECK(sbx_reads(b.base, "file", "key"));
	return 0;
}

static void child_exit_status(void *arg)
{
	(void)arg;
	FYAI_TCHECK(!fyai_ns_hide(NULL, 0, NULL, 0, NULL, 0, NULL));
	_exit(7);
}

static void child_killed(void *arg)
{
	(void)arg;
	FYAI_TCHECK(!fyai_ns_hide(NULL, 0, NULL, 0, NULL, 0, NULL));
	raise(SIGKILL);
}

/* The caller sees one child, with the status of the program. */
int ns_exit_status(void)
{
	struct ns_box b;

	if (!ns_open(&b))
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(sbx_run(child_exit_status, &b) == 7);
	FYAI_TCHECK(sbx_run(child_killed, &b) == 128 + SIGKILL);
	return 0;
}

static void child_binds(void *arg)
{
	struct ns_box *b = arg;
	char src[PATH_MAX], ro[PATH_MAX], rw[PATH_MAX];
	const struct fyai_sandbox_mount mounts[] = {
		{ .source = src, .target = ro, .readonly = true },
		{ .source = src, .target = rw },
	};

	fyai_test_path(src, sizeof(src), "%s/src", b->base);
	fyai_test_path(ro, sizeof(ro), "%s/ro", b->base);
	fyai_test_path(rw, sizeof(rw), "%s/rw", b->base);
	FYAI_TCHECK(!fyai_ns_hide(NULL, 0, mounts, 2, NULL, 0, NULL));
	FYAI_TCHECK(sbx_reads(b->base, "ro/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "ro/file", O_WRONLY) == EROFS);
	FYAI_TCHECK(!sbx_open(b->base, "rw/new", O_WRONLY | O_CREAT));
}

int ns_binds(void)
{
	struct ns_box b;

	if (!ns_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "src", NULL);
	sbx_make(b.base, "src/file", "data");
	sbx_make(b.base, "ro", NULL);
	sbx_make(b.base, "rw", NULL);
	FYAI_TCHECK(!sbx_run(child_binds, &b));
	/* A write through the bind is a write of the source. */
	FYAI_TCHECK(!sbx_open(b.base, "src/new", O_RDONLY));
	/* The mounts were of that namespace only. */
	FYAI_TCHECK(sbx_open(b.base, "ro/file", O_RDONLY) == ENOENT);
	return 0;
}

static void child_overlay(void *arg)
{
	struct ns_box *b = arg;
	char src[PATH_MAX], dst[PATH_MAX], upper[PATH_MAX], work[PATH_MAX];
	const struct fyai_sandbox_mount mount = {
		.kind = FYAI_MOUNT_OVERLAY, .source = src, .target = dst,
		.upper = upper, .work = work,
	};
	int fd;
	char path[PATH_MAX];

	fyai_test_path(src, sizeof(src), "%s/src", b->base);
	fyai_test_path(dst, sizeof(dst), "%s/dst", b->base);
	fyai_test_path(upper, sizeof(upper), "%s/upper", b->base);
	fyai_test_path(work, sizeof(work), "%s/work", b->base);
	/* Not every kernel and file system takes an overlay here. */
	if (fyai_ns_hide(NULL, 0, &mount, 1, NULL, 0, NULL))
		_exit(FYAI_TEST_SKIP);
	FYAI_TCHECK(sbx_reads(b->base, "dst/file", "data"));
	fyai_test_path(path, sizeof(path), "%s/file", dst);
	fd = open(path, O_WRONLY | O_TRUNC);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(write(fd, "new", 3) == 3);
	close(fd);
	FYAI_TCHECK(sbx_reads(b->base, "dst/file", "new"));
	FYAI_TCHECK(sbx_reads(b->base, "src/file", "data"));
}

int ns_overlay(void)
{
	struct ns_box b;
	char work[PATH_MAX];
	int rc;

	if (!ns_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "src", NULL);
	sbx_make(b.base, "src/file", "data");
	sbx_make(b.base, "dst", NULL);
	sbx_make(b.base, "upper", NULL);
	sbx_make(b.base, "work", NULL);
	rc = sbx_run(child_overlay, &b);
	if (rc == FYAI_TEST_SKIP) {
		printf("skip: no overlay\n");
		return FYAI_TEST_SKIP;
	}
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(sbx_reads(b.base, "src/file", "data"));
	FYAI_TCHECK(sbx_reads(b.base, "upper/file", "new"));
	/* The overlay leaves a directory of mode 0 that no walk can enter. */
	fyai_test_path(work, sizeof(work), "%s/work/work", b.base);
	FYAI_TCHECK(!rmdir(work) || errno == ENOENT);
	return 0;
}

static void child_tmpfs(void *arg)
{
	struct ns_box *b = arg;
	char dir[PATH_MAX], keep[PATH_MAX];
	const struct fyai_sandbox_path tmpfs[] = {
		{ .path = dir, .mode = FYAI_SB_RW, .size_bytes = 1 << 20 },
		{ .path = keep, .mode = FYAI_SB_RO, .reveal = true },
	};

	fyai_test_path(dir, sizeof(dir), "%s/dir", b->base);
	fyai_test_path(keep, sizeof(keep), "%s/dir/keep", b->base);
	FYAI_TCHECK(!fyai_ns_tmpfs_ready(tmpfs, 2, false));
	FYAI_TCHECK(!fyai_ns_hide(NULL, 0, NULL, 0, tmpfs, 2, NULL));
	FYAI_TCHECK(fyai_ns_tmpfs_ready(tmpfs, 2, false));
	FYAI_TCHECK(sbx_open(b->base, "dir/other", O_RDONLY) == ENOENT);
	FYAI_TCHECK(sbx_reads(b->base, "dir/keep/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "dir/keep/file", O_WRONLY) == EROFS);
	FYAI_TCHECK(!sbx_open(b->base, "dir/new", O_WRONLY | O_CREAT));
}

int ns_tmpfs_and_reveal(void)
{
	struct ns_box b;

	if (!ns_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "dir", NULL);
	sbx_make(b.base, "dir/other", "key");
	sbx_make(b.base, "dir/keep", NULL);
	sbx_make(b.base, "dir/keep/file", "data");
	FYAI_TCHECK(!sbx_run(child_tmpfs, &b));
	FYAI_TCHECK(sbx_reads(b.base, "dir/other", "key"));
	FYAI_TCHECK(sbx_open(b.base, "dir/new", O_RDONLY) == ENOENT);
	return 0;
}
