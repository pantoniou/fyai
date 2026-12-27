/*
 * fysandbox_test.h - what the tests of libfysandbox share
 *
 * Confinement and namespaces cannot be undone, so each check that applies one
 * runs in a child of its own.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYSANDBOX_TEST_H
#define FYSANDBOX_TEST_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

/* Run @fn in a child and return its exit status, 128 + signal when killed. */
static inline int sbx_run(void (*fn)(void *arg), void *arg)
{
	int status;
	pid_t pid;

	fflush(NULL);
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		fn(arg);
		fflush(NULL);
		fyai_test_coverage_flush();
		_exit(0);
	}
	while (waitpid(pid, &status, 0) < 0)
		FYAI_TCHECK(errno == EINTR);
	return WIFEXITED(status) ? WEXITSTATUS(status) :
				   128 + WTERMSIG(status);
}

/*
 * A directory of this test, below the working directory: /tmp is granted to
 * every confined tool, so nothing in it can be denied. False when the working
 * directory is itself there.
 */
static inline bool sbx_base(char *base, size_t size)
{
	char cwd[PATH_MAX], *made;

	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));
	if (!strncmp(cwd, "/tmp/", 5) || !strncmp(cwd, "/var/tmp/", 9)) {
		printf("skip: the working directory is below /tmp\n");
		return false;
	}
	fyai_test_path(base, size, "%s/sbx-XXXXXX", cwd);
	made = mkdtemp(base);
	FYAI_TCHECK(made);
	FYAI_TCHECK(!fyai_test_scratch_add(base));
	return true;
}

/* Make the file @base/@name, or the directory when @text is NULL. */
static inline void sbx_make(const char *base, const char *name,
			    const char *text)
{
	char path[PATH_MAX];
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", base, name);
	if (!text) {
		FYAI_TCHECK(!mkdir(path, 0700));
		return;
	}
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	close(fd);
}

/* 0 when @base/@name opens with @flags, else the errno. */
static inline int sbx_open(const char *base, const char *name, int flags)
{
	char path[PATH_MAX];
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", base, name);
	fd = open(path, flags | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

/* Whether the text of @base/@name can be read and is @text. */
static inline bool sbx_reads(const char *base, const char *name,
			     const char *text)
{
	char path[PATH_MAX], buf[256];
	ssize_t n;
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", base, name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0)
		return false;
	buf[n] = '\0';
	return !strcmp(buf, text);
}

#ifdef FYAI_SANDBOX_H
/* Most grants of a spec that sbx_apply() takes. */
#define SBX_ALLOW_MAX 8

/*
 * fyai_sandbox_apply(). A coverage build also grants the directory of the
 * counts, below the working directory: a confined child writes them as it
 * ends. No test reads or writes there.
 */
static inline int sbx_apply(const struct fyai_sandbox_spec *spec)
{
#ifdef FYAI_COVERAGE
	struct fyai_sandbox_path allow[SBX_ALLOW_MAX + 1];
	struct fyai_sandbox_spec copy = *spec;
	char cwd[PATH_MAX], counts[PATH_MAX + 16];
	size_t i;

	FYAI_TCHECK(spec->allow_n <= SBX_ALLOW_MAX);
	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));
	fyai_test_path(counts, sizeof(counts), "%s/CMakeFiles", cwd);
	for (i = 0; i < spec->allow_n; i++)
		allow[i] = spec->allow[i];
	allow[i] = (struct fyai_sandbox_path){ .path = counts,
					       .mode = FYAI_SB_RW };
	copy.allow = allow;
	copy.allow_n++;
	return fyai_sandbox_apply(&copy);
#else
	return fyai_sandbox_apply(spec);
#endif
}
#endif

#endif
