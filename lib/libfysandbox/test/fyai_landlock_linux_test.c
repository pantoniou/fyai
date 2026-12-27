/*
 * fyai_landlock_linux_test.c - what a confined process can reach
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "fyai_sandbox.h"
#include "fysandbox_test.h"

FYAI_TEST_ENTRY(landlock, project_and_grants, landlock_project_and_grants)
FYAI_TEST_ENTRY(landlock, read_all, landlock_read_all)
FYAI_TEST_ENTRY(landlock, allow_wins_over_deny, landlock_allow_wins)
FYAI_TEST_ENTRY(landlock, links_grant_nothing, landlock_links)
FYAI_TEST_ENTRY(landlock, path_filter, landlock_path_filter)
FYAI_TEST_ENTRY(landlock, tcp_ports, landlock_tcp_ports)
FYAI_TEST_ENTRY(landlock, udp_denied, landlock_udp_denied)

struct box {
	char base[PATH_MAX];
	int abi;
	int port[2];		/* two listeners of the loopback */
};

static bool box_open(struct box *b)
{
	b->abi = fyai_sandbox_abi();
	if (b->abi < 1) {
		printf("skip: no Landlock\n");
		return false;
	}
	return sbx_base(b->base, sizeof(b->base));
}

/* Apply @spec, which must work on a kernel that has what it asks for. */
static void apply(const struct fyai_sandbox_spec *spec)
{
	FYAI_TCHECK(!fyai_sandbox_apply(spec));
}

static void child_project(void *arg)
{
	struct box *b = arg;
	char proj[PATH_MAX], secret[PATH_MAX], arena[PATH_MAX];
	char ro[PATH_MAX], edit[PATH_MAX], app[PATH_MAX], path[PATH_MAX];
	const char *deny[2] = { secret, arena };
	struct fyai_sandbox_path allow[] = {
		{ .path = ro, .mode = FYAI_SB_RO },
		{ .path = edit, .mode = FYAI_SB_EDIT },
		{ .path = app, .mode = FYAI_SB_APPEND },
	};
	const struct fyai_sandbox_spec spec = {
		.project_root = proj,
		.deny = deny, .deny_n = 2,
		.allow = allow, .allow_n = 3,
		.strict = true,
	};
	const char *base = b->base;
	DIR *dir;

	fyai_test_path(proj, sizeof(proj), "%s/proj", base);
	fyai_test_path(secret, sizeof(secret), "%s/proj/secret", base);
	fyai_test_path(arena, sizeof(arena), "%s/proj/.fyai", base);
	fyai_test_path(ro, sizeof(ro), "%s/ro", base);
	fyai_test_path(edit, sizeof(edit), "%s/edit", base);
	fyai_test_path(app, sizeof(app), "%s/append", base);
	apply(&spec);

	/* The project: all of it but what is denied. */
	FYAI_TCHECK(sbx_reads(base, "proj/sub/file", "data"));
	FYAI_TCHECK(!sbx_open(base, "proj/sub/file", O_WRONLY));
	FYAI_TCHECK(!sbx_open(base, "proj/sub/new", O_WRONLY | O_CREAT));
	FYAI_TCHECK(sbx_open(base, "proj/secret", O_RDONLY) == EACCES);
	FYAI_TCHECK(sbx_open(base, "proj/secret", O_WRONLY) == EACCES);
	FYAI_TCHECK(sbx_open(base, "proj/.fyai/arena", O_RDONLY) == EACCES);
	/* The cost of a denial: the directory above it only lists. */
	FYAI_TCHECK(sbx_open(base, "proj/new", O_WRONLY | O_CREAT) == EACCES);

	/* Outside of each grant there is nothing. */
	FYAI_TCHECK(sbx_open(base, "out/file", O_RDONLY) == EACCES);
	FYAI_TCHECK(sbx_open(base, "out/new", O_WRONLY | O_CREAT) == EACCES);

	FYAI_TCHECK(sbx_reads(base, "ro/file", "data"));
	FYAI_TCHECK(sbx_open(base, "ro/file", O_WRONLY) == EACCES);
	FYAI_TCHECK(sbx_open(base, "ro/new", O_WRONLY | O_CREAT) == EACCES);

	/* Edit changes what exists, and makes and removes nothing. */
	FYAI_TCHECK(!sbx_open(base, "edit/file", O_WRONLY | O_TRUNC));
	FYAI_TCHECK(sbx_open(base, "edit/new", O_WRONLY | O_CREAT) == EACCES);
	fyai_test_path(path, sizeof(path), "%s/edit/file", base);
	FYAI_TCHECK(unlink(path) == -1 && errno == EACCES);

	FYAI_TCHECK(!sbx_open(base, "append/file", O_WRONLY | O_APPEND));
	if (b->abi >= 3)
		FYAI_TCHECK(sbx_open(base, "append/file",
				     O_WRONLY | O_TRUNC) == EACCES);
	FYAI_TCHECK(sbx_open(base, "append/new", O_WRONLY | O_CREAT) == EACCES);

	/* The system is there to read, and "/" is not listed. */
	dir = opendir("/usr");
	FYAI_TCHECK(dir);
	closedir(dir);
	FYAI_TCHECK(!opendir("/") && errno == EACCES);
}

/* What a confined process starts is confined too. */
static void child_inherits(void *arg)
{
	struct box *b = arg;
	const struct fyai_sandbox_spec spec = { .strict = true };
	pid_t pid;
	int status;

	apply(&spec);
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid)
		_exit(sbx_open(b->base, "out/file", O_RDONLY) == EACCES ? 0 : 1);
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	FYAI_TCHECK(WIFEXITED(status) && !WEXITSTATUS(status));
}

int landlock_project_and_grants(void)
{
	struct box b = {};

	if (!box_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "proj", NULL);
	sbx_make(b.base, "proj/sub", NULL);
	sbx_make(b.base, "proj/sub/file", "data");
	sbx_make(b.base, "proj/secret", "key");
	sbx_make(b.base, "proj/.fyai", NULL);
	sbx_make(b.base, "proj/.fyai/arena", "state");
	sbx_make(b.base, "out", NULL);
	sbx_make(b.base, "out/file", "data");
	sbx_make(b.base, "ro", NULL);
	sbx_make(b.base, "ro/file", "data");
	sbx_make(b.base, "edit", NULL);
	sbx_make(b.base, "edit/file", "data");
	sbx_make(b.base, "append", NULL);
	sbx_make(b.base, "append/file", "data");
	FYAI_TCHECK(!sbx_run(child_project, &b));
	FYAI_TCHECK(!sbx_run(child_inherits, &b));
	/* The parent is as it was. */
	FYAI_TCHECK(sbx_reads(b.base, "proj/secret", "key"));
	return 0;
}

static void child_read_all(void *arg)
{
	struct box *b = arg;
	char denied[PATH_MAX];
	const char *deny[1] = { denied };
	const struct fyai_sandbox_spec spec = {
		.read_all = true, .list_root = true,
		.deny = deny, .deny_n = 1, .deny_global_n = 1,
		.strict = true,
	};
	DIR *dir;

	fyai_test_path(denied, sizeof(denied), "%s/out/secret", b->base);
	apply(&spec);
	FYAI_TCHECK(sbx_reads(b->base, "out/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "out/file", O_WRONLY) == EACCES);
	FYAI_TCHECK(sbx_open(b->base, "out/secret", O_RDONLY) == EACCES);
	dir = opendir("/");
	FYAI_TCHECK(dir);
	closedir(dir);
}

int landlock_read_all(void)
{
	struct box b = {};

	if (!box_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "out", NULL);
	sbx_make(b.base, "out/file", "data");
	sbx_make(b.base, "out/secret", "key");
	FYAI_TCHECK(!sbx_run(child_read_all, &b));
	return 0;
}

static void child_allow_wins(void *arg)
{
	struct box *b = arg;
	char proj[PATH_MAX], file[PATH_MAX];
	const char *deny[1] = { file };
	const struct fyai_sandbox_path allow = { .path = file,
						 .mode = FYAI_SB_RO };
	const struct fyai_sandbox_spec spec = {
		.project_root = proj,
		.deny = deny, .deny_n = 1,
		.allow = &allow, .allow_n = 1,
		.strict = true,
	};

	fyai_test_path(proj, sizeof(proj), "%s/proj", b->base);
	fyai_test_path(file, sizeof(file), "%s/proj/file", b->base);
	apply(&spec);
	FYAI_TCHECK(sbx_reads(b->base, "proj/file", "data"));
	FYAI_TCHECK(sbx_open(b->base, "proj/file", O_WRONLY) == EACCES);
}

int landlock_allow_wins(void)
{
	struct box b = {};

	if (!box_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "proj", NULL);
	sbx_make(b.base, "proj/file", "data");
	FYAI_TCHECK(!sbx_run(child_allow_wins, &b));
	return 0;
}

static void child_links(void *arg)
{
	struct box *b = arg;
	char proj[PATH_MAX], secret[PATH_MAX];
	const char *deny[1] = { secret };
	const struct fyai_sandbox_spec spec = {
		.project_root = proj,
		.deny = deny, .deny_n = 1,
		.strict = true,
	};

	fyai_test_path(proj, sizeof(proj), "%s/proj", b->base);
	fyai_test_path(secret, sizeof(secret), "%s/proj/secret", b->base);
	apply(&spec);
	FYAI_TCHECK(sbx_open(b->base, "proj/secret", O_RDONLY) == EACCES);
	FYAI_TCHECK(sbx_open(b->base, "proj/alias", O_RDONLY) == EACCES);
	FYAI_TCHECK(sbx_open(b->base, "proj/away/file", O_RDONLY) == EACCES);
}

/* A link beside a denied path grants neither it nor what is outside. */
int landlock_links(void)
{
	char link[PATH_MAX];
	struct box b = {};

	if (!box_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "proj", NULL);
	sbx_make(b.base, "proj/secret", "key");
	sbx_make(b.base, "out", NULL);
	sbx_make(b.base, "out/file", "data");
	fyai_test_path(link, sizeof(link), "%s/proj/alias", b.base);
	FYAI_TCHECK(!symlink("secret", link));
	fyai_test_path(link, sizeof(link), "%s/proj/away", b.base);
	FYAI_TCHECK(!symlink("../out", link));
	FYAI_TCHECK(!sbx_run(child_links, &b));
	return 0;
}

static void child_path_filter(void *arg)
{
	struct box *b = arg;
	char proj[PATH_MAX], path[3 * PATH_MAX], want[2 * PATH_MAX];
	struct fyai_sandbox_spec spec = {
		.project_root = proj, .filter_path = true, .strict = true,
	};

	fyai_test_path(proj, sizeof(proj), "%s/proj", b->base);
	fyai_test_path(path, sizeof(path), "/usr/bin:%s/out:rel:%s/bin:",
		       b->base, proj);
	fyai_test_path(want, sizeof(want), "/usr/bin:%s/bin", proj);
	FYAI_TCHECK(!setenv("PATH", path, 1));
	apply(&spec);
	FYAI_TCHECK(!strcmp(getenv("PATH"), want));
}

int landlock_path_filter(void)
{
	struct box b = {};

	if (!box_open(&b))
		return FYAI_TEST_SKIP;
	sbx_make(b.base, "proj", NULL);
	FYAI_TCHECK(!sbx_run(child_path_filter, &b));
	return 0;
}

/* A listener of the loopback on a free port. */
static int listener(int *port)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };
	socklen_t len = sizeof(addr);
	int fd;

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
	FYAI_TCHECK(!listen(fd, 4));
	FYAI_TCHECK(!getsockname(fd, (struct sockaddr *)&addr, &len));
	*port = ntohs(addr.sin_port);
	return fd;
}

/* 0 when a connection to @port is made, else the errno. */
static int dial(int port)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };
	int fd, rc;

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons((uint16_t)port);
	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	FYAI_TCHECK(fd >= 0);
	rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) ? errno : 0;
	close(fd);
	return rc;
}

static void child_tcp(void *arg)
{
	struct box *b = arg;
	const uint16_t ports[1] = { (uint16_t)b->port[0] };
	const struct fyai_sandbox_spec spec = {
		.restrict_tcp = true, .tcp_ports = ports, .tcp_ports_n = 1,
		.restrict_tcp_bind = true, .strict = true,
	};
	struct sockaddr_in addr = { .sin_family = AF_INET };
	int fd;

	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	apply(&spec);
	FYAI_TCHECK(!dial(b->port[0]));
	FYAI_TCHECK(dial(b->port[1]) == EACCES);
	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1);
	FYAI_TCHECK(errno == EACCES);
	close(fd);
}

int landlock_tcp_ports(void)
{
	struct box b = {};
	int fd[2], i;

	if (!fyai_sandbox_net_restrictable(-1)) {
		printf("skip: %s\n", fyai_sandbox_tcp_limit());
		return FYAI_TEST_SKIP;
	}
	for (i = 0; i < 2; i++)
		fd[i] = listener(&b.port[i]);
	FYAI_TCHECK(!sbx_run(child_tcp, &b));
	for (i = 0; i < 2; i++)
		close(fd[i]);
	return 0;
}

static void child_udp(void *arg)
{
	const struct fyai_sandbox_spec spec = {
		.deny_udp = true, .strict = true,
	};
	int fd;

	(void)arg;
	apply(&spec);
	FYAI_TCHECK(socket(AF_INET, SOCK_DGRAM, 0) == -1);
	FYAI_TCHECK(socket(AF_INET6, SOCK_DGRAM, 0) == -1);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	FYAI_TCHECK(fd >= 0);
	close(fd);
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	FYAI_TCHECK(fd >= 0);
	close(fd);
}

int landlock_udp_denied(void)
{
	if (fyai_sandbox_abi() < 1 || !fyai_sandbox_udp_deniable()) {
		printf("skip: no filter of UDP\n");
		return FYAI_TEST_SKIP;
	}
	FYAI_TCHECK(!sbx_run(child_udp, NULL));
	return 0;
}
