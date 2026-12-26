/*
 * fyai_event_md_test.c - the markdown fenced stream on the event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * The tests of the event library are in lib/libfyev/test. This case needs the
 * application context. Every wait carries a hard outer bound.
 */

/* Diagnostics raised from this file are the test harness's own. */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>

#include "fyai.h"
#include "fyai_diag.h"
#include "fyai_event.h"
#include "fyai_markdown.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(event, flush_timer_retires, event_flush_timer_retires)

/* A minimal context so the loop reports through the real diagnostic layer
 * rather than a special test path. */
static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop };

/* The connection component is held by the context; set up before any test runs. */
static void __attribute__((constructor)) test_link_setup(void)
{
	fyai_test_attach(&test_ctx);
}

/* Outer bound for any wait in this file. */
#define TEST_BOUND_MS 5000

static void test_flush_timer_retires(void)
{
	struct fyai_fenced_stream fs;
	struct fyai_event_loop *el;
	FILE *fp;
	fyai_event_ms_t deadline;
	unsigned int baseline;
	int rc;
	int i;

	el = fyai_ctx_loop(&test_ctx);
	FYAI_TCHECK(el);
	baseline = fyai_event_loop_source_count(el);
	fp = tmpfile();
	FYAI_TCHECK(fp);
	test_cfg.tool_update_interval_ms = 100;
	rc = fyai_fenced_stream_start(&fs, &test_ctx, &test_cfg, NULL, 20,
				      NULL, fp, true);
	FYAI_TCHECK(!rc);
	for (i = 0; i < 3; i++) {
		/* Keep the deadline far enough ahead to arm the timer. */
		fs.next_render_ms = fyai_event_now_ms() + 50;
		rc = fyai_fenced_stream_push(&fs, "progress\n", 9);
		FYAI_TCHECK(!rc);
		FYAI_TCHECK(fyai_event_loop_source_count(el) == baseline + 1);
		/* mac os coalesces timers, so wait until the deadline */
		deadline = fyai_event_now_ms() + TEST_BOUND_MS;
		do {
			rc = fyai_event_loop_step(el, TEST_BOUND_MS);
			FYAI_TCHECK(rc >= 0);
		} while (!rc && fyai_event_now_ms() < deadline);
		FYAI_TCHECK(rc == 1);
		FYAI_TCHECK(fyai_event_loop_source_count(el) == baseline);
	}
	fyai_fenced_stream_finish(&fs);
	fclose(fp);
	test_cfg.tool_update_interval_ms = 0;

	printf("ok - fenced stream flush timers retire\n");
}

int event_flush_timer_retires(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);

	test_flush_timer_retires();

	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	fyai_event_pool_drain(fyai_test_loop_of(&test_ctx));
	return 0;
}
