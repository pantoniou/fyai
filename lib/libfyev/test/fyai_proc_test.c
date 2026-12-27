/* SPDX-License-Identifier: MIT */
/* Process helpers. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_pidfd.h"
#include "fyai_proc.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(utils, kill_group_guard, utils_kill_group_guard)
FYAI_TEST_ENTRY(utils, pidfd, utils_pidfd)
FYAI_TEST_ENTRY(utils, proc_children_read, utils_proc_children_read)

int utils_pidfd(void)
{
	pid_t child, got = 0;
	int fd, p[2], rc;

	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		for (;;)
			pause();
	}
	fd = fyai_pidfd_open(child);
	if (fd == -ENOSYS) {
		(void)kill(child, SIGKILL);
		(void)waitpid(child, NULL, 0);
		return FYAI_TEST_SKIP;
	}
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!fyai_pidfd_alive(fd));
	FYAI_TCHECK(!fyai_pidfd_pid(fd, &got));
	FYAI_TCHECK(got == child);

	FYAI_TCHECK(!kill(child, SIGKILL));
	FYAI_TCHECK(waitpid(child, NULL, 0) == child);
	FYAI_TCHECK(fyai_pidfd_alive(fd) == -ESRCH);
	got = 0;
	FYAI_TCHECK(fyai_pidfd_pid(fd, &got) == -ESRCH && !got);
	close(fd);

	rc = fyai_pidfd_open(-1);
	FYAI_TCHECK(rc == -EINVAL);
	/* A descriptor that names no process. */
	FYAI_TCHECK(!pipe(p));
	FYAI_TCHECK(fyai_pidfd_pid(p[0], &got) == -EIO);
	FYAI_TCHECK(fyai_pidfd_alive(p[0]) == -EBADF);
	close(p[0]);
	close(p[1]);
	FYAI_TCHECK(fyai_pidfd_pid(p[0], &got) == -ENOENT);
	return 0;
}

static const char *children_file(const char *content, size_t len)
{
	const char *path = fyai_test_scratch_file("children", NULL);
	FILE *fp = fopen(path, "w");

	FYAI_TCHECK(fp);
	FYAI_TCHECK(fwrite(content, 1, len, fp) == len);
	FYAI_TCHECK(!fclose(fp));
	return path;
}

int utils_proc_children_read(void)
{
	char big[5 * 400 + 1];
	pid_t out[512];
	const char *path;
	size_t i, n;

	/* A pid counts only when the blank after it was read. */
	path = children_file("12 345 67", 9);
	n = fyai_proc_children_read(path, out, 8);
	FYAI_TCHECK(n == 2 && out[0] == 12 && out[1] == 345);
	n = fyai_proc_children_read(path, out, 1);
	FYAI_TCHECK(n == 1 && out[0] == 12);
	FYAI_TCHECK(!fyai_proc_children_read(path, out, 0));
	FYAI_TCHECK(!fyai_proc_children_read("/nonexistent/children", out, 8));

	/* A list longer than one read keeps the numbers that it splits. */
	for (i = 0; i < 400; i++)
		snprintf(big + i * 5, 6, "%zu ", 1000 + i);
	path = children_file(big, 2000);
	n = fyai_proc_children_read(path, out, 512);
	FYAI_TCHECK(n == 400);
	for (i = 0; i < n; i++)
		FYAI_TCHECK(out[i] == (pid_t)(1000 + i));
	return 0;
}

/*
 * A group kill of pid 1 or less is kill(-1): every process of the user. The
 * refused calls send signal 0, so a guard that let one through still harms
 * nothing. A real group gets the signal.
 */
int utils_kill_group_guard(void)
{
	static const pid_t bad[] = { 1, 0, -1, -1234 };
	pid_t child;
	size_t i;
	int status;

	for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		errno = 0;
		FYAI_TCHECK(fyai_kill_group(bad[i], 0) == -1 && errno == EINVAL);
	}
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		(void)setpgid(0, 0);
		pause();
		_exit(0);
	}
	(void)setpgid(child, child);
	FYAI_TCHECK(!fyai_kill_group(child, SIGKILL));
	FYAI_TCHECK(waitpid(child, &status, 0) == child);
	FYAI_TCHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	printf("ok - fyai_kill_group() refuses a pid of 1 or less\n");
	return 0;
}
