/* SPDX-License-Identifier: MIT */
/* Process helpers. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_proc.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(utils, kill_group_guard, utils_kill_group_guard)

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
