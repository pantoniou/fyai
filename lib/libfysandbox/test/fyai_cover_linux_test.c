/*
 * fyai_cover_linux_test.c - the holder that hides paths from each tool
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <signal.h>

#include "fyai_cover.h"
#include "fyai_ns.h"
#include "fysandbox_test.h"

FYAI_TEST_ENTRY(cover, inherited, cover_inherited)
FYAI_TEST_ENTRY(cover, choice, cover_choice)
FYAI_TEST_ENTRY(cover, userns_holder, cover_userns_holder)
FYAI_TEST_ENTRY(cover, bwrap_holder, cover_bwrap_holder)

struct cover_box {
	char base[PATH_MAX];
	char secret[PATH_MAX];
	const char *paths[1];
	struct fyai_cover *cover;
	pid_t holder;
};

/* A cover of one secret file, with the variables of this test. */
static void cover_open(struct cover_box *b,
		       const struct fyai_cover_vars *inherited)
{
	const struct fyai_cover_vars names = {
		.holder = "FYT_HOLDER", .paths = "FYT_PATHS",
		.tmpfs = "FYT_TMPFS",
	};
	const struct fyai_cover_vars none = {};

	b->cover = fyai_cover_create();
	FYAI_TCHECK(b->cover);
	fyai_cover_init(b->cover, &names, inherited ? inherited : &none);
}

static bool cover_files(struct cover_box *b)
{
	if (!sbx_base(b->base, sizeof(b->base)))
		return false;
	sbx_make(b->base, "secret", "key");
	fyai_test_path(b->secret, sizeof(b->secret), "%s/secret", b->base);
	b->paths[0] = b->secret;
	return true;
}

/* A program that was started by the owner of a holder only uses it. */
int cover_inherited(void)
{
	const struct fyai_cover_vars vars = {
		.holder = "4321", .paths = "/a/b\n/c\n",
	};
	const struct fyai_cover_vars bad = { .holder = "0", .paths = "/c\n" };
	struct cover_box b = {};

	cover_open(&b, &vars);
	FYAI_TCHECK(fyai_cover_holder(b.cover) == 4321);
	FYAI_TCHECK(!fyai_cover_owner(b.cover));
	FYAI_TCHECK(fyai_cover_covers(b.cover, "/a/b"));
	FYAI_TCHECK(fyai_cover_covers(b.cover, "/c"));
	FYAI_TCHECK(!fyai_cover_covers(b.cover, "/a"));
	fyai_cover_release(b.cover);
	FYAI_TCHECK(!fyai_cover_holder(b.cover));
	FYAI_TCHECK(!fyai_cover_covers(b.cover, "/c"));
	fyai_cover_destroy(b.cover);

	cover_open(&b, &bad);
	FYAI_TCHECK(!fyai_cover_holder(b.cover));
	fyai_cover_destroy(b.cover);
	fyai_cover_destroy(NULL);
	return 0;
}

int cover_choice(void)
{
	struct cover_box b = {};
	bool userns, bwrap;
	pid_t holder = 1;

	FYAI_TCHECK(fyai_cover_supported());
	cover_open(&b, NULL);
	FYAI_TCHECK(fyai_cover_select(b.cover, "none", NULL, 0, &holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_NONE);
	FYAI_TCHECK(!holder && !fyai_cover_holder(b.cover));
	fyai_cover_probe(b.cover, &userns, &bwrap);
	FYAI_TCHECK(userns == fyai_ns_hide_usable());
	FYAI_TCHECK(!userns || !bwrap);
	/* One call makes its own namespaces and needs no holder. */
	if (userns) {
		FYAI_TCHECK(fyai_cover_select(b.cover, "auto", NULL, 0, &holder,
					      FYAI_COVER_START_CALL, NULL, 0) ==
			    FYAI_COVER_USERNS);
		FYAI_TCHECK(!holder);
	}
	fyai_cover_destroy(b.cover);
	return 0;
}

/* A tool that joins: the secret is hidden, and it leaves a process. */
static void child_join(void *arg)
{
	struct cover_box *b = arg;
	int null, fd[2];
	char byte;
	pid_t pid;

	FYAI_TCHECK(!fyai_cover_join(b->holder, NULL, 0, NULL, 0, NULL));
	FYAI_TCHECK(!sbx_reads(b->base, "secret", "key"));
	FYAI_TCHECK(!pipe2(fd, O_CLOEXEC));
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		execl("/bin/sleep", "sleep", "60", (char *)NULL);
		_exit(127);
	}
	/* The exec closed the pipe: the program is what the list shows. */
	close(fd[1]);
	FYAI_TCHECK(read(fd[0], &byte, 1) == 0);
	_exit(5);
}

/* Join the holder of @b, and check what it gives and what it keeps. */
static void cover_check(struct cover_box *b)
{
	pid_t members[8], same = 0;
	size_t n;

	FYAI_TCHECK(b->holder > 0 && fyai_cover_holder(b->cover) == b->holder);
	FYAI_TCHECK(fyai_cover_owner(b->cover));
	FYAI_TCHECK(fyai_cover_covers(b->cover, b->secret));
	FYAI_TCHECK(getenv("FYT_HOLDER") &&
		    atoi(getenv("FYT_HOLDER")) == b->holder);
	/* The holder serves each later tool. */
	FYAI_TCHECK(fyai_cover_select(b->cover, "auto", b->paths, 1, &same,
				      FYAI_COVER_JOIN_ONLY, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	FYAI_TCHECK(same == b->holder);

	FYAI_TCHECK(sbx_run(child_join, b) == 5);
	n = fyai_cover_members(b->cover, members, 8);
	FYAI_TCHECK(n >= 1);
	FYAI_TCHECK(sbx_reads(b->base, "secret", "key"));
}

/* The holder and what it holds end with the release. */
static void cover_end(struct cover_box *b)
{
	pid_t members[8];
	size_t n, i;
	int tries;

	n = fyai_cover_members(b->cover, members, 8);
	FYAI_TCHECK(n >= 1);
	fyai_cover_release(b->cover);
	fyai_cover_drain(b->cover);
	FYAI_TCHECK(!fyai_cover_reap(b->cover));
	FYAI_TCHECK(!fyai_cover_holder(b->cover) && !getenv("FYT_HOLDER"));
	for (i = 0; i < n; i++) {
		for (tries = 0; tries < 500 && !kill(members[i], 0); tries++)
			usleep(10000);
		FYAI_TCHECK(kill(members[i], 0) == -1 && errno == ESRCH);
	}
}

static void child_abandon(void *arg)
{
	struct cover_box *b = arg;

	fyai_cover_abandon(b->cover);
	FYAI_TCHECK(!fyai_cover_owner(b->cover));
}

int cover_userns_holder(void)
{
	struct cover_box b = {};

	if (!fyai_ns_hide_usable()) {
		printf("skip: no user namespaces\n");
		return FYAI_TEST_SKIP;
	}
	if (!cover_files(&b))
		return FYAI_TEST_SKIP;
	cover_open(&b, NULL);
	fyai_cover_set_grace(b.cover, 200);
	FYAI_TCHECK(fyai_cover_select(b.cover, "userns", b.paths, 1, &b.holder,
				      FYAI_COVER_START_SCOPE, NULL, 0) ==
		    FYAI_COVER_BWRAP);
	cover_check(&b);
	/* A forked child gives up its share and the holder stays. */
	FYAI_TCHECK(!sbx_run(child_abandon, &b));
	FYAI_TCHECK(sbx_run(child_join, &b) == 5);
	cover_end(&b);
	fyai_cover_destroy(b.cover);
	return 0;
}

int cover_bwrap_holder(void)
{
	struct cover_box b = {};

	if (!cover_files(&b))
		return FYAI_TEST_SKIP;
	cover_open(&b, NULL);
	if (fyai_cover_select(b.cover, "bwrap", b.paths, 1, &b.holder,
			      FYAI_COVER_START_SCOPE, NULL, 0) !=
	    FYAI_COVER_BWRAP) {
		printf("skip: bubblewrap cannot hold a cover here\n");
		fyai_cover_destroy(b.cover);
		return FYAI_TEST_SKIP;
	}
	cover_check(&b);
	cover_end(&b);
	fyai_cover_destroy(b.cover);
	return 0;
}
