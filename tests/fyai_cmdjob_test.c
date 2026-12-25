/*
 * fyai_cmdjob_test.c - unit tests for the command jobs of the event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_cmdjob.h"
#include "fyai_event.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"
#include "fyai_loop_priv.h"

FYAI_TEST_ENTRY(cmdjob, stdin_to_stdout, cmdjob_stdin_to_stdout)
FYAI_TEST_ENTRY(cmdjob, large_stdin_is_fed_in_chunks, cmdjob_large_stdin)
FYAI_TEST_ENTRY(cmdjob, exit_status_is_reported, cmdjob_exit_status)
FYAI_TEST_ENTRY(cmdjob, output_limit_kills, cmdjob_output_limit)
FYAI_TEST_ENTRY(cmdjob, time_limit_kills, cmdjob_time_limit)
FYAI_TEST_ENTRY(cmdjob, cancel_does_not_call_done, cmdjob_cancel)

#define STEP_TIMEOUT_MS 10000

static struct fyai_cfg cfg;
static struct fyai_loop loop = { .dump_fd = -1 };
static struct fyai_ctx ctx = { .cfg = &cfg, .loop = &loop };

struct result {
	int calls;
	int status;
	size_t len;
	char *out;
};

static void done(void *userdata, int status, const void *out, size_t len)
{
	struct result *r = userdata;

	r->calls++;
	r->status = status;
	r->len = len;
	free(r->out);
	r->out = malloc(len + 1);
	if (r->out) {
		memcpy(r->out, out, len);
		r->out[len] = '\0';
	}
}

/* Run the loop until @r has its answer; false at the test limit. */
static bool wait_done(struct result *r)
{
	struct fyai_event_loop *el = fyai_ctx_loop(&ctx);
	fyai_event_ms_t end = fyai_event_now_ms() + STEP_TIMEOUT_MS;

	while (!r->calls && fyai_event_now_ms() < end)
		if (fyai_event_loop_step(el, 100) < 0)
			return false;
	return r->calls > 0;
}

int cmdjob_stdin_to_stdout(void)
{
	struct result r = {0};
	struct fyai_cmdjob *job;

	job = fyai_cmdjob_start(&ctx, "cat", "hello", 5, 1024, 0, done, &r);
	FYAI_TCHECK(job);
	FYAI_TCHECK(r.calls == 0);	/* never from inside the start */
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.calls == 1 && r.status == 0);
	FYAI_TCHECK(r.out && !strcmp(r.out, "hello"));
	free(r.out);
	return 0;
}

int cmdjob_large_stdin(void)
{
	struct result r = {0};
	size_t n = 1024 * 1024, i;
	char *in = malloc(n);

	FYAI_TCHECK(in);
	for (i = 0; i < n; i++)
		in[i] = (char)('a' + i % 26);
	FYAI_TCHECK(fyai_cmdjob_start(&ctx, "cat", in, n, 2 * n, 0, done, &r));
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.status == 0 && r.len == n);
	FYAI_TCHECK(r.out && !memcmp(r.out, in, n));
	free(r.out);
	free(in);
	return 0;
}

int cmdjob_exit_status(void)
{
	struct result r = {0};

	FYAI_TCHECK(fyai_cmdjob_start(&ctx, "echo x; exit 3", NULL, 0, 1024, 0,
				      done, &r));
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.status == 3 && r.out && !strcmp(r.out, "x\n"));
	free(r.out);
	/* A command that never reads its input is not an error of the job. */
	memset(&r, 0, sizeof(r));
	FYAI_TCHECK(fyai_cmdjob_start(&ctx, "true", "ignored", 7, 1024, 0,
				      done, &r));
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.status == 0 && r.len == 0);
	free(r.out);
	return 0;
}

int cmdjob_output_limit(void)
{
	struct result r = {0};

	FYAI_TCHECK(fyai_cmdjob_start(&ctx, "yes", NULL, 0, 4096, 0, done, &r));
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.status == -1 && r.len <= 4096);
	free(r.out);
	return 0;
}

int cmdjob_time_limit(void)
{
	struct result r = {0};

	FYAI_TCHECK(fyai_cmdjob_start(&ctx, "sleep 30", NULL, 0, 1024, 100,
				      done, &r));
	FYAI_TCHECK(wait_done(&r));
	FYAI_TCHECK(r.status == -1);
	free(r.out);
	return 0;
}

int cmdjob_cancel(void)
{
	struct result r = {0};
	struct fyai_event_loop *el = fyai_ctx_loop(&ctx);
	struct fyai_cmdjob *job;
	int i;

	job = fyai_cmdjob_start(&ctx, "sleep 30", NULL, 0, 1024, 0, done, &r);
	FYAI_TCHECK(job);
	fyai_cmdjob_cancel(job);
	for (i = 0; i < 5; i++)
		FYAI_TCHECK(fyai_event_loop_step(el, 20) >= 0);
	FYAI_TCHECK(r.calls == 0);
	fyai_cmdjob_cancel(NULL);
	return 0;
}
