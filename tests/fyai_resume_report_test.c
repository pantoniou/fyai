/*
 * fyai_resume_report_test.c - unit tests for OSC 7577 program resume reports
 *
 * The vectors are the examples of the Program Resume Protocol specification,
 * which uses the token dummy-token-replace-me.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_resume_report.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(resume_report, spec_vectors_match, resume_vectors)
FYAI_TEST_ENTRY(resume_report, unreportable_is_refused, resume_refused)
FYAI_TEST_ENTRY(resume_report, limits_are_enforced, resume_limits)
FYAI_TEST_ENTRY(resume_report, token_validity, resume_token)
FYAI_TEST_ENTRY(resume_report, open_removes_the_token, resume_open_env)
FYAI_TEST_ENTRY(resume_report, set_sends_once_and_clears, resume_set_clear)
FYAI_TEST_ENTRY(resume_report, handoff_is_for_the_exec_only, resume_handoff)
FYAI_TEST_ENTRY(resume_report, state_machine, resume_states)
FYAI_TEST_ENTRY(resume_report, host_writes_the_reports, resume_emit)

#define TOKEN "dummy-token-replace-me"
#define T0 1795543200

static const char *vec_clear =
	"\033]7577;pid=74877:time=1795543200:clear=1:mac="
	"c30603369f98fef581a4098be889175b0c74f0641e49f8b25f4326cb38f97c93"
	"\033\\";
static const char *vec_nvim =
	"\033]7577;pid=74877:time=1795543200:argv=bnZpbQ==,LVM=,"
	"L2hvbWUvdXNlci8ubG9jYWwvc3RhdGUvbnZpbS9zZXNzaW9ucy84ZjJjMWQudmlt:mac="
	"9dbb99bfb856749a87563839d7ce9062818d78cf25909db93f309e0cd3b1909b"
	"\033\\";
static const char *vec_lazygit =
	"\033]7577;pid=74877:time=1795543200:argv=bGF6eWdpdA==:"
	"cwd=L2hvbWUvdXNlci9zcmMvcHJvamVjdA==:mac="
	"35cb909805c380336efd3689a125acc774a9dec8422a1d21492ebec06ca758e1"
	"\033\\";
static const char *vec_wrap =
	"\033]7577;pid=90412:time=1795543200:argv=cmVzdW1lLXdyYXA=,c3No,"
	"ZGV2Ym94:mac="
	"e76149d0ba54a83570ffab0583867dacdfa23928ba9d18604f0badea88b62b65"
	"\033\\";

static int build(char *out, size_t cap, pid_t pid, const char *const *argv,
		 size_t argc, const char *cwd)
{
	return fyai_resume_build(out, cap, pid, T0, TOKEN, argv, argc, cwd);
}

int resume_vectors(void)
{
	char out[FYAI_RESUME_MAX_BYTES + 1];
	const char *nvim[] = { "nvim", "-S",
		"/home/user/.local/state/nvim/sessions/8f2c1d.vim" };
	const char *lazygit[] = { "lazygit" };
	const char *wrap[] = { "resume-wrap", "ssh", "devbox" };
	int n;

	n = build(out, sizeof(out), 74877, NULL, 0, NULL);
	FYAI_TCHECK(n == (int)strlen(vec_clear) && !strcmp(out, vec_clear));
	n = build(out, sizeof(out), 74877, nvim, 3, NULL);
	FYAI_TCHECK(n == (int)strlen(vec_nvim) && !strcmp(out, vec_nvim));
	n = build(out, sizeof(out), 74877, lazygit, 1, "/home/user/src/project");
	FYAI_TCHECK(n == (int)strlen(vec_lazygit) && !strcmp(out, vec_lazygit));
	n = build(out, sizeof(out), 90412, wrap, 3, NULL);
	FYAI_TCHECK(n == (int)strlen(vec_wrap) && !strcmp(out, vec_wrap));
	return 0;
}

int resume_refused(void)
{
	char out[FYAI_RESUME_MAX_BYTES + 1];
	const char *rel[] = { "./fyai" };
	const char *dash[] = { "-fyai" };
	const char *win[] = { "C:fyai" };
	const char *nl[] = { "fyai", "a\nb" };
	const char *c1[] = { "fyai", "a\xc2\x85" "b" };
	const char *bad[] = { "fyai", "a\xff" };
	const char *overlong[] = { "fyai", "\xc0\x80" };
	const char *empty_first[] = { "" };
	const char *empty_arg[] = { "fyai", "" };
	const char *ok[] = { "fyai", "resume", "m\xc3\xa9" };
	const char *one[] = { "fyai" };

	FYAI_TCHECK(build(out, sizeof(out), 1, rel, 1, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, dash, 1, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, win, 1, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, nl, 2, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, c1, 2, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, bad, 2, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, overlong, 2, NULL) < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, empty_first, 1, NULL) < 0);
	/* An empty argument is an argument, except as the program. */
	FYAI_TCHECK(build(out, sizeof(out), 1, empty_arg, 2, NULL) > 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, ok, 3, NULL) > 0);
	/* The directory must be absolute text. */
	FYAI_TCHECK(build(out, sizeof(out), 1, one, 1, "rel/dir") < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, one, 1, "/a\tb") < 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, one, 1, "/ok") > 0);
	/* The owner and the time are required. */
	FYAI_TCHECK(build(out, sizeof(out), 0, one, 1, NULL) < 0);
	FYAI_TCHECK(fyai_resume_build(out, sizeof(out), 1, 0, TOKEN, one, 1,
				      NULL) < 0);
	/* A buffer that is too small is an error, not a cut-off report. */
	FYAI_TCHECK(build(out, 16, 1, one, 1, NULL) < 0);
	return 0;
}

int resume_limits(void)
{
	char out[FYAI_RESUME_MAX_BYTES + 1];
	const char *many[FYAI_RESUME_MAX_ARGV + 1];
	char big[FYAI_RESUME_MAX_BYTES];
	const char *huge[] = { "fyai", big };
	size_t i;

	for (i = 0; i < FYAI_RESUME_MAX_ARGV + 1; i++)
		many[i] = "a";
	many[0] = "fyai";
	/* 64 elements is the minimum every terminal accepts. */
	FYAI_TCHECK(build(out, sizeof(out), 1, many, FYAI_RESUME_MAX_ARGV,
			  NULL) > 0);
	FYAI_TCHECK(build(out, sizeof(out), 1, many, FYAI_RESUME_MAX_ARGV + 1,
			  NULL) < 0);
	/* The whole sequence stays within 2048 bytes. */
	memset(big, 'x', sizeof(big));
	big[1000] = '\0';
	FYAI_TCHECK(build(out, sizeof(out), 1, huge, 2, NULL) > 0 &&
		    strlen(out) <= FYAI_RESUME_MAX_BYTES);
	big[1000] = 'x';
	big[1600] = '\0';
	FYAI_TCHECK(build(out, sizeof(out), 1, huge, 2, NULL) < 0);
	return 0;
}

int resume_token(void)
{
	char t[80];

	FYAI_TCHECK(!fyai_resume_token_valid(NULL));
	FYAI_TCHECK(fyai_resume_token_valid(TOKEN));
	memset(t, 'a', sizeof(t));
	t[21] = '\0';
	FYAI_TCHECK(!fyai_resume_token_valid(t));
	t[22] = '\0';
	t[21] = 'a';
	FYAI_TCHECK(fyai_resume_token_valid(t));
	t[22] = 'a';
	t[64] = '\0';
	FYAI_TCHECK(fyai_resume_token_valid(t));
	t[64] = 'a';
	t[65] = '\0';
	FYAI_TCHECK(!fyai_resume_token_valid(t));
	FYAI_TCHECK(!fyai_resume_token_valid("aaaaaaaaaaaaaaaaaaaaaa:"));
	FYAI_TCHECK(!fyai_resume_token_valid("aaaaaaaaaaaaaaaaaaaaaa;a"));
	return 0;
}

int resume_open_env(void)
{
	struct fyai_resume_report *r;
	char line[64] = "";
	FILE *f;

	unsetenv(FYAI_RESUME_TOKEN_ENV);
	FYAI_TCHECK(!fyai_resume_report_open());

	setenv(FYAI_RESUME_TOKEN_ENV, TOKEN, 1);
	r = fyai_resume_report_open();
	FYAI_TCHECK(r);
	/* No child can inherit it. */
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));
	f = popen("printenv OSC7577_TOKEN; echo end", "r");
	FYAI_TCHECK(f);
	FYAI_TCHECK(fgets(line, sizeof(line), f));
	pclose(f);
	FYAI_TCHECK(!strcmp(line, "end\n"));
	fyai_resume_report_close(r);

	/* An invalid token is removed too, and turns the feature off. */
	setenv(FYAI_RESUME_TOKEN_ENV, "short", 1);
	FYAI_TCHECK(!fyai_resume_report_open());
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));
	return 0;
}

static time_t fixed_clock(void)
{
	return T0;
}

/* Read what is waiting on @fd into @buf; the pipe is non-blocking. */
static size_t slurp(int fd, char *buf, size_t cap)
{
	ssize_t n = read(fd, buf, cap - 1);

	buf[n > 0 ? n : 0] = '\0';
	return n > 0 ? (size_t)n : 0;
}

int resume_set_clear(void)
{
	struct fyai_resume_report *r;
	const char *cmd[] = { "fyai", "resume", "main" };
	const char *cmd2[] = { "fyai", "resume", "other" };
	const char *bad[] = { "fyai", "a\nb" };
	char got[FYAI_RESUME_MAX_BYTES + 1], want[FYAI_RESUME_MAX_BYTES + 1];
	int p[2];
	pid_t pid = getpid();

	FYAI_TCHECK(!pipe(p));
	setenv(FYAI_RESUME_TOKEN_ENV, TOKEN, 1);
	r = fyai_resume_report_open();
	FYAI_TCHECK(r);
	/* Inert until the frontend enables it. */
	fyai_resume_report_set_fd(r, p[1]);
	FYAI_TCHECK(fyai_resume_report_set(r, cmd, 3, "/tmp") < 0);
	FYAI_TCHECK(fyai_resume_report_clear(r) < 0);
	fyai_resume_report_enable(r);
	fyai_resume_report_set_clock(r, fixed_clock);
	/* Reads must not block when nothing is there. */
	FYAI_TCHECK(fcntl(p[0], F_SETFL, O_NONBLOCK) == 0);

	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, "/tmp"));
	FYAI_TCHECK(fyai_resume_build(want, sizeof(want), pid, T0, TOKEN, cmd, 3,
				      "/tmp") > 0);
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) == strlen(want) &&
		    !strcmp(got, want));

	/* The same command is not sent again. */
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, "/tmp"));
	FYAI_TCHECK(!slurp(p[0], got, sizeof(got)));

	/* A new command is. */
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd2, 3, "/tmp"));
	FYAI_TCHECK(fyai_resume_build(want, sizeof(want), pid, T0, TOKEN, cmd2,
				      3, "/tmp") > 0);
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) == strlen(want) &&
		    !strcmp(got, want));

	/* A command that cannot be reported clears the earlier one. */
	FYAI_TCHECK(!fyai_resume_report_set(r, bad, 2, NULL));
	FYAI_TCHECK(fyai_resume_build(want, sizeof(want), pid, T0, TOKEN, NULL,
				      0, NULL) > 0);
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) == strlen(want) &&
		    !strcmp(got, want));

	/* A clear after a clear is not repeated; a new command is again. */
	FYAI_TCHECK(!fyai_resume_report_clear(r));
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, NULL));
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) > 0 &&
		    strstr(got, "argv=") && !strstr(got, "clear=1"));

	/* The token never appears in what was written. */
	FYAI_TCHECK(!strstr(got, TOKEN));

	fyai_resume_report_close(r);
	close(p[0]);
	close(p[1]);
	return 0;
}

int resume_handoff(void)
{
	struct fyai_resume_report *r;
	pid_t child;
	int status;

	setenv(FYAI_RESUME_TOKEN_ENV, TOKEN, 1);
	r = fyai_resume_report_open();
	FYAI_TCHECK(r);
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));

	/* A reporter that was not enabled hands nothing over. */
	fyai_resume_handoff();
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));
	fyai_resume_report_enable(r);

	/* The token is back for the exec, and only until it is taken out. */
	fyai_resume_handoff();
	FYAI_TCHECK(getenv(FYAI_RESUME_TOKEN_ENV) &&
		    !strcmp(getenv(FYAI_RESUME_TOKEN_ENV), TOKEN));
	fyai_resume_handoff_end();
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));

	/* A forked child is not the process that took the token. */
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		fyai_resume_handoff();
		_exit(getenv(FYAI_RESUME_TOKEN_ENV) ? 1 : 0);
	}
	FYAI_TCHECK(waitpid(child, &status, 0) == child);
	FYAI_TCHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* A closed reporter has nothing to hand over. */
	fyai_resume_report_close(r);
	fyai_resume_handoff();
	FYAI_TCHECK(!getenv(FYAI_RESUME_TOKEN_ENV));
	return 0;
}

int resume_states(void)
{
	struct fyai_resume_report *r;
	const char *cmd[] = { "fyai", "resume", "main" };
	char got[FYAI_RESUME_MAX_BYTES + 1];
	int p[2];

	FYAI_TCHECK(!pipe(p));
	FYAI_TCHECK(fcntl(p[0], F_SETFL, O_NONBLOCK) == 0);
	setenv(FYAI_RESUME_TOKEN_ENV, TOKEN, 1);
	r = fyai_resume_report_open();
	FYAI_TCHECK(r && fyai_resume_report_state(r) == FYAI_RESUME_INERT);
	fyai_resume_report_set_fd(r, p[1]);
	fyai_resume_report_set_clock(r, fixed_clock);

	fyai_resume_report_enable(r);
	FYAI_TCHECK(fyai_resume_report_state(r) == FYAI_RESUME_IDLE);
	/* Clearing nothing sends nothing. */
	FYAI_TCHECK(!fyai_resume_report_clear(r) && !slurp(p[0], got, sizeof(got)));
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, NULL));
	FYAI_TCHECK(fyai_resume_report_state(r) == FYAI_RESUME_REPORTED);
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) > 0);
	FYAI_TCHECK(!fyai_resume_report_clear(r));
	FYAI_TCHECK(fyai_resume_report_state(r) == FYAI_RESUME_IDLE);
	FYAI_TCHECK(strstr((slurp(p[0], got, sizeof(got)), got), "clear=1"));

	/* A lost terminal keeps the record: nothing is sent, nothing cleared. */
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, NULL));
	FYAI_TCHECK(slurp(p[0], got, sizeof(got)) > 0);
	fyai_resume_report_lost(r);
	FYAI_TCHECK(fyai_resume_report_state(r) == FYAI_RESUME_ENDING);
	FYAI_TCHECK(!fyai_resume_report_clear(r) && !fyai_resume_report_set(r, cmd, 2, NULL));
	FYAI_TCHECK(!slurp(p[0], got, sizeof(got)));
	/* Enable cannot revive it. */
	fyai_resume_report_enable(r);
	FYAI_TCHECK(fyai_resume_report_state(r) == FYAI_RESUME_ENDING);

	fyai_resume_report_close(r);
	close(p[0]);
	close(p[1]);
	return 0;
}

static char emitted[FYAI_RESUME_MAX_BYTES + 1];
static size_t emitted_len;
static int emit_rc;

static int emit_cb(void *ctx, const char *buf, size_t len)
{
	(void)ctx;
	if (emit_rc || len >= sizeof(emitted))
		return -1;
	memcpy(emitted, buf, len);
	emitted_len = len;
	emitted[len] = '\0';
	return 0;
}

/* The host writes: no descriptor is opened, and a failed write is retried. */
int resume_emit(void)
{
	struct fyai_resume_report *r;
	const char *cmd[] = { "fyai", "resume", "main" };
	char want[FYAI_RESUME_MAX_BYTES + 1];

	setenv(FYAI_RESUME_TOKEN_ENV, TOKEN, 1);
	r = fyai_resume_report_open();
	FYAI_TCHECK(r);
	fyai_resume_report_enable(r);
	fyai_resume_report_set_clock(r, fixed_clock);
	/* With neither a host nor a descriptor nothing is sent. */
	FYAI_TCHECK(fyai_resume_report_set(r, cmd, 3, "/tmp") < 0);
	fyai_resume_report_set_emit(r, emit_cb, NULL);
	emit_rc = -1;
	FYAI_TCHECK(fyai_resume_report_set(r, cmd, 3, "/tmp") < 0);
	FYAI_TCHECK(!emitted_len);
	emit_rc = 0;
	FYAI_TCHECK(!fyai_resume_report_set(r, cmd, 3, "/tmp"));
	FYAI_TCHECK(fyai_resume_build(want, sizeof(want), getpid(), T0, TOKEN,
				      cmd, 3, "/tmp") > 0);
	FYAI_TCHECK(emitted_len == strlen(want) && !strcmp(emitted, want));
	fyai_resume_report_close(r);
	unsetenv(FYAI_RESUME_TOKEN_ENV);
	return 0;
}
