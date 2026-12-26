/*
 * fynet_test.h - the context of one libfynet unit test
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYNET_TEST_H
#define FYNET_TEST_H

#include <string.h>

#include "fyai_curl.h"
#include "fyai_test.h"

#include "libfydiag.h"
#include "fyai_loop.h"

/* The run function of a test file holds this on its stack. */
struct fynet_test {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;	/* NULL when a test makes none */
	int failures;
};

/* Create the diagnostics and the loop of a test. */
static inline void fynet_test_setup(struct fynet_test *ft)
{
	memset(ft, 0, sizeof(*ft));
	ft->diag = fyai_diag_create();
	ft->loop = fyai_loop_create(ft->diag);
	FYAI_TCHECK(ft->diag && ft->loop);
}

static inline void fynet_test_teardown(struct fynet_test *ft)
{
	if (ft->pump) {
		fyai_curl_pump_release(ft->pump);
		fyai_curl_pump_destroy(ft->pump);
	}
	fyai_loop_destroy(ft->loop);
	fyai_diag_destroy(ft->diag);
}

#endif
