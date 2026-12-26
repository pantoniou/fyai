/*
 * fyai_shell_test.c - tests for the shell-capture options
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#ifdef __APPLE__
#include <sys/event.h>
#endif

#include "fyai.h"
#include "fyai_event.h"
#include "fyai_tools.h"
#include "utils.h"
#include "fyai_shell_capture.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(shell, timeout_stops_command, shell_timeout_stops_command)
FYAI_TEST_ENTRY(shell, timeout_stops_descendant, shell_timeout_stops_descendant)
FYAI_TEST_ENTRY(shell, completion_ignores_open_descendant, shell_completion_ignores_open_descendant)
FYAI_TEST_ENTRY(shell, timeout_spares_quick, shell_timeout_spares_quick)
FYAI_TEST_ENTRY(shell, workdir_changes_dir, shell_workdir_changes_directory)
FYAI_TEST_ENTRY(shell, reads_stdin_is_seen, shell_reads_stdin_is_seen)
FYAI_TEST_ENTRY(shell, bad_workdir_reports_125, shell_bad_workdir_reports_125)
FYAI_TEST_ENTRY(shell, native_timeout_honored, shell_native_timeout_honored)
FYAI_TEST_ENTRY(shell, native_timeout_bounded, shell_native_timeout_bounded)
FYAI_TEST_ENTRY(shell, native_timeout_output, shell_native_timeout_output)

static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop };

static int shell_run(const char *command,
		     const struct shell_command_opts *opts,
		     struct shell_command_result *result)
{
	/* The capture watches SIGTERM, so this loop takes the signals. */
	fyai_test_loop_of(&test_ctx);
	FYAI_TCHECK(!fyai_loop_claim_signals(test_ctx.loop));
	return run_shell_command_capture_cb(&test_ctx, command, result,
					    NULL, NULL, NULL, opts);
}

static void shell_teardown(void)
{
	fyai_loop_release(fyai_test_loop_of(&test_ctx));
}

int shell_timeout_stops_command(void)
{
	struct shell_command_opts opts = { .timeout_ms = 200 };
	struct shell_command_result result = {};
	int rc;

	rc = shell_run("sleep 30", &opts, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(result.timed_out);
	FYAI_TCHECK(result.signaled);

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - a shell time limit stops the command\n");
	return 0;
}

/*
 * Wait for @pid, which is no child of this process, to end: 1 when it ended,
 * 0 at the bound, -1 when the host has no way to wait for a process.
 */
static int descendant_wait_gone(pid_t pid)
{
#if defined(__linux__) && defined(SYS_pidfd_open)
	struct pollfd pfd;
	int fd, rc;

	fd = (int)syscall(SYS_pidfd_open, pid, 0);
	if (fd < 0)
		return errno == ESRCH ? 1 : -1;
	pfd.fd = fd;
	pfd.events = POLLIN;
	do {
		rc = poll(&pfd, 1, 10000);
	} while (rc < 0 && errno == EINTR);
	close(fd);
	return rc > 0;
#elif defined(__APPLE__)
	struct kevent change, out;
	struct timespec bound = { .tv_sec = 10 };
	int kq, rc;

	kq = kqueue();
	if (kq < 0)
		return -1;
	EV_SET(&change, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
	do {
		rc = kevent(kq, &change, 1, &out, 1, &bound);
	} while (rc < 0 && errno == EINTR);
	close(kq);
	/* A process that is gone already makes the registration fail. */
	if (rc < 0)
		return errno == ESRCH ? 1 : -1;
	if (rc > 0 && (out.flags & EV_ERROR))
		return out.data == ESRCH ? 1 : -1;
	return rc > 0;
#else
	(void)pid;
	return -1;
#endif
}

int shell_timeout_stops_descendant(void)
{
	struct shell_command_opts opts = { .timeout_ms = 200 };
	struct shell_command_result result = {};
	char *end;
	long child;
	int alive;
	int rc;
	int i;

	rc = shell_run("sh -c 'trap \"\" TERM; sleep 30' & echo $!; wait",
		       &opts, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(result.timed_out);
	child = strtol(result.stdout_data, &end, 10);
	FYAI_TCHECK(child > 0 && end != result.stdout_data);

	alive = 1;
	rc = descendant_wait_gone((pid_t)child);
	if (rc > 0)
		alive = 0;
	for (i = 0; rc < 0 && i < 200; i++) {
		rc = kill((pid_t)child, 0);
		if (rc < 0 && errno == ESRCH) {
			alive = 0;
			break;
		}
		usleep(10000);
	}
	if (alive)
		(void)kill((pid_t)child, SIGKILL);
	FYAI_TCHECK(!alive);

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - a shell time limit stops a descendant\n");
	return 0;
}

int shell_completion_ignores_open_descendant(void)
{
	struct shell_command_result result = {};
	int rc;

	rc = shell_run("echo captured; sleep 30 & exit 0", NULL, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(!result.signaled);
	FYAI_TCHECK(result.exit_code == 0);
	FYAI_TCHECK(!strcmp(result.stdout_data, "captured\n"));

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - shell completion ignores an open descendant\n");
	return 0;
}

int shell_timeout_spares_quick(void)
{
	struct shell_command_opts opts = { .timeout_ms = 30000 };
	struct shell_command_result result = {};
	int rc;

	rc = shell_run("echo quick", &opts, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(!result.timed_out);
	FYAI_TCHECK(!result.signaled);
	FYAI_TCHECK(result.exit_code == 0);
	FYAI_TCHECK(!strcmp(result.stdout_data, "quick\n"));

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - a shell time limit spares a quick command\n");
	return 0;
}

int shell_workdir_changes_directory(void)
{
	struct shell_command_opts opts = { .workdir = "/" };
	struct shell_command_result result = {};
	int rc;

	rc = shell_run("pwd", &opts, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(result.exit_code == 0);
	FYAI_TCHECK(!strcmp(result.stdout_data, "/\n"));

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - a shell workdir changes the directory\n");
	return 0;
}

int shell_bad_workdir_reports_125(void)
{
	struct shell_command_opts opts = {
		.workdir = "/nonexistent-fyai-shell-test",
	};
	struct shell_command_result result = {};
	int rc;

	rc = shell_run("pwd", &opts, &result);
	FYAI_TCHECK(rc == 0);
	FYAI_TCHECK(!result.signaled);
	FYAI_TCHECK(result.exit_code == 125);
	FYAI_TCHECK(!*result.stdout_data);

	shell_command_result_cleanup(&result);
	shell_teardown();
	printf("ok - an unusable shell workdir is reported\n");
	return 0;
}

/*
 * Test the native Responses `shell_call` path. Read the time limit from
 * `timeout_ms` in the action. Keep the standard result sequence of
 * {stdout, stderr, outcome} after a timeout.
 */
static struct fy_generic_builder *native_setup(long long action_timeout_ms,
					       long long default_timeout_ms,
					       long long max_timeout_ms,
					       const char *command,
					       fy_generic *callp)
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;

	memset(&test_cfg, 0, sizeof(test_cfg));
	memset(&test_ctx, 0, sizeof(test_ctx));
	test_ctx.cfg = &test_cfg;
	test_ctx.loop = &test_loop;
	fyai_test_loop_of(&test_ctx);
	/* The capture watches SIGTERM, so this loop takes the signals. */
	FYAI_TCHECK(!fyai_loop_claim_signals(test_ctx.loop));
	test_cfg.shell_timeout_ms = default_timeout_ms;
	test_cfg.shell_max_timeout_ms = max_timeout_ms;

	gb = fy_generic_builder_create(&gb_cfg);
	if (!gb)
		return NULL;
	fyai_test_transient_of(&test_ctx)->gb = gb;
	fyai_test_arena_of(&test_ctx)->gb = gb;
	fyai_test_arena_of(&test_ctx)->durable_gb = gb;

	*callp = fy_mapping(gb,
		"type", "shell_call",
		"call_id", "call_shell_test",
		"action", fy_mapping(gb,
			"commands", fy_sequence(gb, command),
			"timeout_ms", action_timeout_ms));
	return gb;
}

static void native_teardown(struct fy_generic_builder *gb)
{
	shell_teardown();
	fy_generic_builder_destroy(gb);
	fyai_test_transient_of(&test_ctx)->gb = NULL;
	fyai_test_arena_of(&test_ctx)->gb = NULL;
	fyai_test_arena_of(&test_ctx)->durable_gb = NULL;
}

/* Return the elapsed time of one native shell call in milliseconds. */
static long long native_run(fy_generic call, fy_generic *resultp, bool *okp)
{
	struct timespec t0, t1;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	*resultp = fyai_execute_tool_call(&test_ctx, call, okp);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	return (t1.tv_sec - t0.tv_sec) * 1000 +
	       (t1.tv_nsec - t0.tv_nsec) / 1000000;
}

int shell_native_timeout_honored(void)
{
	struct fy_generic_builder *gb;
	fy_generic call, result, outcome;
	long long elapsed;
	bool ok = true;

	/*
	 * The action requests 200 ms, and the configured default is 60 s.
	 * The action limit must have priority.
	 */
	gb = native_setup(200, 60000, 600000, "sleep 60", &call);
	FYAI_TCHECK(gb);

	elapsed = native_run(call, &result, &ok);
	FYAI_TCHECK(!ok);
	FYAI_TCHECK(elapsed < 30000);

	outcome = fy_get_at_path(result, 0, "outcome");
	FYAI_TCHECK(fy_equal(fy_get(outcome, "type"), "timeout"));
	FYAI_TCHECK(fy_get(outcome, "timeout_ms", 0LL) == 200);
	/* A timeout must not change the result shape. */
	FYAI_TCHECK(fy_is_sequence(result));
	FYAI_TCHECK(fy_is_string(fy_get_at_path(result, 0, "stdout")));
	FYAI_TCHECK(fy_is_string(fy_get_at_path(result, 0, "stderr")));

	native_teardown(gb);
	printf("ok - a native shell call honors its own time limit\n");
	return 0;
}

int shell_native_timeout_bounded(void)
{
	struct fy_generic_builder *gb;
	fy_generic call, result, outcome;
	long long elapsed;
	bool ok = true;

	/* Limit a large request to shell/max_timeout_ms. */
	gb = native_setup(600000, 60000, 200, "sleep 60", &call);
	FYAI_TCHECK(gb);

	elapsed = native_run(call, &result, &ok);
	FYAI_TCHECK(!ok);
	FYAI_TCHECK(elapsed < 30000);

	outcome = fy_get_at_path(result, 0, "outcome");
	FYAI_TCHECK(fy_equal(fy_get(outcome, "type"), "timeout"));
	FYAI_TCHECK(fy_get(outcome, "timeout_ms", 0LL) == 200);

	native_teardown(gb);
	printf("ok - a native shell time limit is bounded by the maximum\n");
	return 0;
}

int shell_native_timeout_output(void)
{
	struct fy_generic_builder *gb;
	fy_generic call, result, out;
	bool ok = true;

	gb = native_setup(400, 10000, 600000, "echo before; sleep 10", &call);
	FYAI_TCHECK(gb);

	(void)native_run(call, &result, &ok);
	FYAI_TCHECK(!ok);

	/* Keep the output that the command produced before the timeout. */
	out = fy_get_at_path(result, 0, "stdout");
	FYAI_TCHECK(fy_is_string(out));
	FYAI_TCHECK(strstr(fy_castp(&out, ""), "before"));
	/*
	 * The outcome identifies the time limit, not the termination signal.
	 * A signal outcome incorrectly indicates a command failure.
	 */
	FYAI_TCHECK(fy_equal(fy_get_at_path(result, 0, "outcome", "type"),
			     "timeout"));

	native_teardown(gb);
	printf("ok - a timed-out native shell call keeps its output\n");
	return 0;
}

/*
 * A program waiting to be answered is not the same as one that is working or
 * one that is asleep, and the difference is what says a session needs input.
 */
int shell_reads_stdin_is_seen(void)
{
	int pipefd[2], ready[2];
	pid_t pid;
	char c;

	FYAI_TCHECK(!pipe(pipefd) && !pipe(ready));

	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		close(pipefd[1]);
		close(ready[0]);
		dup2(pipefd[0], STDIN_FILENO);
		/* Say that the read is next, then stop in it and in nothing else. */
		if (write(ready[1], "r", 1) != 1)
			_exit(1);
		close(ready[1]);
		while (read(STDIN_FILENO, &c, 1) > 0)
			;
		_exit(0);
	}
	close(pipefd[0]);
	close(ready[1]);

	/* The child says that it is about to read. This read wakes then. */
	FYAI_TCHECK(read(ready[0], &c, 1) == 1);
	close(ready[0]);
#ifdef __linux__
	/*
	 * Between its message and the read it runs a few instructions: wait for
	 * the state that the next step needs, without a delay.
	 */
	while (!fyai_process_reads_stdin(pid))
		sched_yield();
	FYAI_TCHECK(fyai_process_reads_stdin(pid));
#endif

	/* Answered, it reads no more: the end of its input ends it. */
	close(pipefd[1]);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;

	/* A process that has gone is not waiting for anything. */
	FYAI_TCHECK(!fyai_process_reads_stdin(pid));
	FYAI_TCHECK(!fyai_process_reads_stdin(-1));
	return 0;
}
