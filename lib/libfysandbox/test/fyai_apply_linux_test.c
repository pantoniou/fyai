/*
 * fyai_apply_linux_test.c - the rest of what a spec asks of the confinement
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <stddef.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/statvfs.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <linux/filter.h>
#include <linux/seccomp.h>

#include "fyai_sandbox.h"
#include "fyai_cover.h"
#include "fyai_ns.h"
#include "fysandbox_test.h"

FYAI_TEST_ENTRY(apply, predicates, apply_predicates)
FYAI_TEST_ENTRY(apply, without_landlock, apply_without_landlock)
FYAI_TEST_ENTRY(apply, scratch_and_grant_kinds, apply_grant_kinds)
FYAI_TEST_ENTRY(apply, root_deny, apply_root_deny)
FYAI_TEST_ENTRY(apply, hide_and_mounts, apply_hide_mounts)
FYAI_TEST_ENTRY(apply, private_tmpfs, apply_tmpfs)
FYAI_TEST_ENTRY(apply, cover_holder, apply_cover_holder)
FYAI_TEST_ENTRY(apply, path_fallback, apply_path_fallback)
FYAI_TEST_ENTRY(apply, tcp_bind_and_udp, apply_tcp_bind_udp)

struct apply_box {
	char base[PATH_MAX];
	int abi;
	pid_t holder;
};

static bool apply_open(struct apply_box *b)
{
	b->abi = fyai_sandbox_abi();
	if (b->abi < 1) {
		printf("skip: no Landlock\n");
		return false;
	}
	return sbx_base(b->base, sizeof(b->base));
}

int apply_predicates(void)
{
	int abi = fyai_sandbox_abi();

	FYAI_TCHECK(abi >= 0);
	FYAI_TCHECK(fyai_sandbox_available() == (abi >= 1));
	FYAI_TCHECK(!fyai_sandbox_net_restrictable(3));
	FYAI_TCHECK(fyai_sandbox_net_restrictable(4));
	FYAI_TCHECK(!fyai_sandbox_udp_restrictable(9));
	FYAI_TCHECK(fyai_sandbox_udp_restrictable(10));
	FYAI_TCHECK(fyai_sandbox_net_restrictable(-1) == (abi >= 4));
	FYAI_TCHECK(fyai_sandbox_udp_restrictable(-1) == (abi >= 10));
	FYAI_TCHECK(strstr(fyai_sandbox_tcp_limit(), "ABI 4"));
	FYAI_TCHECK(strstr(fyai_sandbox_udp_limit(), "ABI 10"));
	return 0;
}

/* Make the system call @nr fail with @error in this process. */
static void deny_syscall(int nr, int error)
{
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			 offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned int)nr, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | error),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog = {
		.len = sizeof(filter) / sizeof(filter[0]), .filter = filter,
	};

	FYAI_TCHECK(!prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0));
	FYAI_TCHECK(!prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog));
}

static void child_no_landlock(void *arg)
{
	struct apply_box *b = arg;
	const struct fyai_sandbox_path tmpfs = { .path = b->base };
	struct fyai_sandbox_spec spec = { .strict = true };

	deny_syscall(SYS_landlock_create_ruleset, ENOSYS);
	FYAI_TCHECK(!fyai_sandbox_abi());
	FYAI_TCHECK(!fyai_sandbox_available());
	FYAI_TCHECK(!fyai_sandbox_net_restrictable(-1));
	FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
	/* Not strict: the tool runs unconfined. */
	spec.strict = false;
	FYAI_TCHECK(!fyai_sandbox_apply(&spec));
	FYAI_TCHECK(!sbx_open(b->base, "made", O_WRONLY | O_CREAT));
	/* A required tmpfs has no fallback. */
	spec.tmpfs = &tmpfs;
	spec.tmpfs_n = 1;
	FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
}

static void child_broken_landlock(void *arg)
{
	(void)arg;
	deny_syscall(SYS_landlock_create_ruleset, EPERM);
	FYAI_TCHECK(fyai_sandbox_abi() == -1);
	FYAI_TCHECK(!fyai_sandbox_available());
}

int apply_without_landlock(void)
{
	struct apply_box b = {};

	if (!sbx_base(b.base, sizeof(b.base)))
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(!sbx_run(child_no_landlock, &b));
	FYAI_TCHECK(!sbx_run(child_broken_landlock, &b));
	return 0;
}

static void child_grant_kinds(void *arg)
{
	struct apply_box *b = arg;
	char scratch[PATH_MAX], secret[PATH_MAX], file[PATH_MAX];
	char link[PATH_MAX], gone[PATH_MAX];
	const char *deny[] = { secret };
	const struct fyai_sandbox_path allow[] = {
		{ .path = file, .mode = FYAI_SB_RW },
		{ .path = gone, .mode = FYAI_SB_RW },
		{ .path = link, .mode = FYAI_SB_RO },
	};
	const struct fyai_sandbox_spec spec = {
		.scratch_root = scratch,
		.allow = allow, .allow_n = 3,
		.deny = deny, .deny_n = 1, .deny_global_n = 1,
		.strict = true,
	};

	fyai_test_path(scratch, sizeof(scratch), "%s/scratch", b->base);
	fyai_test_path(secret, sizeof(secret), "%s/scratch/secret", b->base);
	fyai_test_path(file, sizeof(file), "%s/one", b->base);
	fyai_test_path(gone, sizeof(gone), "%s/gone", b->base);
	fyai_test_path(link, sizeof(link), "%s/link", b->base);
	FYAI_TCHECK(!sbx_apply(&spec));
	/* The scratch of a view takes its global denies. */
	FYAI_TCHECK(!sbx_open(b->base, "scratch/sub/new", O_WRONLY | O_CREAT));
	FYAI_TCHECK(sbx_open(b->base, "scratch/secret", O_RDONLY) == EACCES);
	/* A grant of one file carries the file rights only. */
	FYAI_TCHECK(!sbx_open(b->base, "one", O_WRONLY | O_TRUNC));
	FYAI_TCHECK(sbx_open(b->base, "two", O_RDONLY) == EACCES);
	FYAI_TCHECK(sbx_open(b->base, "three", O_WRONLY | O_CREAT) == EACCES);
	/* A missing grant is skipped; an allow entry that is a link is followed. */
	FYAI_TCHECK(sbx_reads(b->base, "target/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "target/file", O_WRONLY) == EACCES);
}

int apply_grant_kinds(void)
{
	struct apply_box b = {};
	char link[PATH_MAX];

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "scratch", NULL);
	sbx_make(b.base, "scratch/sub", NULL);
	sbx_make(b.base, "scratch/secret", "key");
	sbx_make(b.base, "one", "data");
	sbx_make(b.base, "two", "data");
	sbx_make(b.base, "target", NULL);
	sbx_make(b.base, "target/file", "data");
	fyai_test_path(link, sizeof(link), "%s/link", b.base);
	FYAI_TCHECK(!symlink("target", link));
	FYAI_TCHECK(!sbx_run(child_grant_kinds, &b));
	return 0;
}

static void child_root_deny(void *arg)
{
	struct apply_box *b = arg;
	char denied[PATH_MAX], deep[PATH_MAX];
	/* A denied path that does not exist takes nothing else away. */
	const char *deny[] = { denied, deep };
	const struct fyai_sandbox_spec spec = {
		.read_all = true,
		.deny = deny, .deny_n = 2, .deny_global_n = 2,
		.strict = true,
	};

	fyai_test_path(denied, sizeof(denied), "%s/secret", b->base);
	fyai_test_path(deep, sizeof(deep), "%s/no/such/path", b->base);
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(sbx_reads(b->base, "plain", "data"));
	FYAI_TCHECK(sbx_open(b->base, "secret", O_RDONLY) == EACCES);
	/* The carve-out of a deny keeps the listing right on the root. */
	FYAI_TCHECK(open("/", O_RDONLY | O_DIRECTORY) >= 0);
}

int apply_root_deny(void)
{
	struct apply_box b = {};

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "plain", "data");
	sbx_make(b.base, "secret", "key");
	FYAI_TCHECK(!sbx_run(child_root_deny, &b));
	return 0;
}

static void child_hide_mounts(void *arg)
{
	struct apply_box *b = arg;
	char proj[PATH_MAX], hidden[PATH_MAX], src[PATH_MAX], dst[PATH_MAX];
	const char *hide[] = { hidden };
	const struct fyai_sandbox_mount mount = {
		.source = src, .target = dst, .readonly = true,
	};
	const struct fyai_sandbox_spec spec = {
		.project_root = proj, .hide = hide, .hide_n = 1,
		.mount = &mount, .mount_n = 1, .strict = true,
	};

	fyai_test_path(proj, sizeof(proj), "%s/proj", b->base);
	fyai_test_path(hidden, sizeof(hidden), "%s/proj/.fyai", b->base);
	fyai_test_path(src, sizeof(src), "%s/src", b->base);
	fyai_test_path(dst, sizeof(dst), "%s/proj/dst", b->base);
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(sbx_open(b->base, "proj/.fyai/arena", O_RDONLY));
	/* A hidden path leaves the directory above it writable. */
	FYAI_TCHECK(!sbx_open(b->base, "proj/new", O_WRONLY | O_CREAT));
	FYAI_TCHECK(sbx_reads(b->base, "proj/dst/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "proj/dst/file", O_WRONLY) == EROFS);
}

int apply_hide_mounts(void)
{
	struct apply_box b = {};

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return FYAI_TEST_SKIP;
	}
	sbx_make(b.base, "proj", NULL);
	sbx_make(b.base, "proj/.fyai", NULL);
	sbx_make(b.base, "proj/.fyai/arena", "state");
	sbx_make(b.base, "proj/dst", NULL);
	sbx_make(b.base, "src", NULL);
	sbx_make(b.base, "src/file", "data");
	FYAI_TCHECK(!sbx_run(child_hide_mounts, &b));
	FYAI_TCHECK(sbx_reads(b.base, "proj/.fyai/arena", "state"));
	FYAI_TCHECK(sbx_open(b.base, "proj/new", O_RDONLY) == 0);
	return 0;
}

static void child_apply_tmpfs(void *arg)
{
	struct apply_box *b = arg;
	char dir[PATH_MAX], tmpdir[PATH_MAX];
	const struct fyai_sandbox_path tmpfs = {
		.path = dir, .mode = FYAI_SB_RW,
	};
	const struct fyai_sandbox_spec spec = {
		.tmpfs = &tmpfs, .tmpfs_n = 1, .strict = true,
	};

	fyai_test_path(dir, sizeof(dir), "%s/dir", b->base);
	fyai_test_path(tmpdir, sizeof(tmpdir), "%s/dir/tmp", b->base);
	FYAI_TCHECK(!setenv("TMPDIR", tmpdir, 1));
	FYAI_TCHECK(!sbx_apply(&spec));
	/* The host TMPDIR is under the cover and is gone: /tmp stands in. */
	FYAI_TCHECK(!strcmp(getenv("TMPDIR"), "/tmp"));
	FYAI_TCHECK(sbx_open(b->base, "dir/old", O_RDONLY) == ENOENT);
	FYAI_TCHECK(!sbx_open(b->base, "dir/new", O_WRONLY | O_CREAT));
}

int apply_tmpfs(void)
{
	struct apply_box b = {};

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return FYAI_TEST_SKIP;
	}
	sbx_make(b.base, "dir", NULL);
	sbx_make(b.base, "dir/tmp", NULL);
	sbx_make(b.base, "dir/old", "data");
	FYAI_TCHECK(!sbx_run(child_apply_tmpfs, &b));
	FYAI_TCHECK(sbx_reads(b.base, "dir/old", "data"));
	FYAI_TCHECK(sbx_open(b.base, "dir/new", O_RDONLY) == ENOENT);
	return 0;
}

static void child_join_apply(void *arg)
{
	struct apply_box *b = arg;
	char proj[PATH_MAX];
	const struct fyai_sandbox_spec spec = {
		.project_root = proj, .cover_holder = b->holder, .strict = true,
	};

	fyai_test_path(proj, sizeof(proj), "%s/proj", b->base);
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(!sbx_reads(b->base, "proj/secret", "key"));
	FYAI_TCHECK(!sbx_open(b->base, "proj/new", O_WRONLY | O_CREAT));
}

static void child_join_gone(void *arg)
{
	struct apply_box *b = arg;
	const struct fyai_sandbox_spec spec = {
		.cover_holder = b->holder, .strict = true,
	};

	FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
}

int apply_cover_holder(void)
{
	const struct fyai_cover_vars none = {};
	struct apply_box b = {};
	char secret[PATH_MAX];
	const char *paths[] = { secret };
	struct fyai_cover *cover;

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return FYAI_TEST_SKIP;
	}
	sbx_make(b.base, "proj", NULL);
	sbx_make(b.base, "proj/secret", "key");
	fyai_test_path(secret, sizeof(secret), "%s/proj/secret", b.base);
	cover = fyai_cover_create();
	FYAI_TCHECK(cover);
	fyai_cover_init(cover, &none, &none);
	FYAI_TCHECK(fyai_cover_select(cover, "userns", paths, 1, &b.holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(!sbx_run(child_join_apply, &b));
	fyai_cover_release(cover);
	fyai_cover_drain(cover);
	FYAI_TCHECK(!sbx_run(child_join_gone, &b));
	fyai_cover_destroy(cover);
	return 0;
}

static void child_path_fallback(void *arg)
{
	struct apply_box *b = arg;
	char longdir[5000];
	struct fyai_sandbox_spec spec = {
		.filter_path = true, .strict = true,
	};

	/* Nothing left, and an entry too long to test, select the system. */
	memset(longdir, 'a', sizeof(longdir) - 1);
	longdir[0] = '/';
	longdir[sizeof(longdir) - 1] = '\0';
	FYAI_TCHECK(!setenv("PATH", longdir, 1));
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(!strcmp(getenv("PATH"), "/usr/local/bin:/usr/bin:/bin"));
	/* No PATH stays no PATH. */
	FYAI_TCHECK(!unsetenv("PATH"));
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(!getenv("PATH"));
	(void)b;
}

int apply_path_fallback(void)
{
	struct apply_box b = {};

	if (!apply_open(&b))
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(!sbx_run(child_path_fallback, &b));
	return 0;
}

/* 0 when a socket of @type binds to @port of the loopback, else the errno. */
static int bind_port(int type, int port)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };
	int fd, rc;

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons((uint16_t)port);
	fd = socket(AF_INET, type | SOCK_CLOEXEC, 0);
	FYAI_TCHECK(fd >= 0);
	rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr)) ? errno : 0;
	close(fd);
	return rc;
}

/* A port that is free now. */
static int free_port(int type)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };
	socklen_t len = sizeof(addr);
	int fd;

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	fd = socket(AF_INET, type | SOCK_CLOEXEC, 0);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
	FYAI_TCHECK(!getsockname(fd, (struct sockaddr *)&addr, &len));
	close(fd);
	return ntohs(addr.sin_port);
}

struct port_box {
	int abi;
	int tcp[2], udp[2];
};

static void child_tcp_bind(void *arg)
{
	struct port_box *p = arg;
	const uint16_t ports[] = { (uint16_t)p->tcp[0] };
	const struct fyai_sandbox_spec spec = {
		.restrict_tcp_bind = true,
		.tcp_bind_ports = ports, .tcp_bind_ports_n = 1,
		.strict = true,
	};

	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(!bind_port(SOCK_STREAM, p->tcp[0]));
	FYAI_TCHECK(bind_port(SOCK_STREAM, p->tcp[1]) == EACCES);
}

static void child_udp_ports(void *arg)
{
	struct port_box *p = arg;
	const uint16_t send[] = { (uint16_t)p->udp[0] };
	const uint16_t local[] = { (uint16_t)p->udp[1] };
	struct fyai_sandbox_spec spec = {
		.restrict_udp = true,
		.udp_ports = send, .udp_ports_n = 1,
		.udp_bind_ports = local, .udp_bind_ports_n = 1,
	};

	/* A kernel that cannot restrict fails closed, strict or not. */
	if (p->abi < 10) {
		FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
		spec.strict = true;
		FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
		return;
	}
	spec.strict = true;
	FYAI_TCHECK(!sbx_apply(&spec));
	FYAI_TCHECK(!bind_port(SOCK_DGRAM, p->udp[1]));
}

static void child_tcp_unavailable(void *arg)
{
	struct port_box *p = arg;
	struct fyai_sandbox_spec spec = { .restrict_tcp = true };

	if (p->abi >= 4)
		return;
	FYAI_TCHECK(fyai_sandbox_apply(&spec) == -1);
}

int apply_tcp_bind_udp(void)
{
	struct port_box p = {};

	p.abi = fyai_sandbox_abi();
	if (p.abi < 1) {
		printf("skip: no Landlock\n");
		return FYAI_TEST_SKIP;
	}
	p.tcp[0] = free_port(SOCK_STREAM);
	do {
		p.tcp[1] = free_port(SOCK_STREAM);
	} while (p.tcp[1] == p.tcp[0]);
	p.udp[0] = free_port(SOCK_DGRAM);
	p.udp[1] = free_port(SOCK_DGRAM);
	if (p.abi >= 4)
		FYAI_TCHECK(!sbx_run(child_tcp_bind, &p));
	FYAI_TCHECK(!sbx_run(child_tcp_unavailable, &p));
	FYAI_TCHECK(!sbx_run(child_udp_ports, &p));
	return 0;
}
