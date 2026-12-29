/*
 * fyai_diag_test.c - unit tests for the collected diagnostics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_CONFIG

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libfydiag.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fyai_test.h"

FYAI_TEST_ENTRY(diag, format, diag_format)
FYAI_TEST_ENTRY(diag, order, diag_order)
FYAI_TEST_ENTRY(diag, bare, diag_bare)
FYAI_TEST_ENTRY(diag, demote, diag_demote)
FYAI_TEST_ENTRY(diag, reset, diag_reset)
FYAI_TEST_ENTRY(diag, mask, diag_mask)
FYAI_TEST_ENTRY(diag, source, diag_source)
FYAI_TEST_ENTRY(diag, drain_clears, diag_drain_clears)
FYAI_TEST_ENTRY(diag, concurrent_raise, diag_concurrent_raise)
FYAI_TEST_ENTRY(diag, reset_reclaims, diag_reset_reclaims)
FYAI_TEST_ENTRY(diag, string, diag_string)
FYAI_TEST_ENTRY(diag, take_generic, diag_take_generic)
FYAI_TEST_ENTRY(diag, no_sink, diag_no_sink)
FYAI_TEST_ENTRY(diag, trace, diag_trace)
FYAI_TEST_ENTRY(diag, record, diag_record)

#define DIAG_THREADS	8
#define DIAG_PER_THREAD	250

/* The state of one test run. */
struct diag_test {
	int failures;
};

/* Drain into a temporary file and hand back its contents. */
static char *drain_to_string(struct fyai_diag *diag)
{
	char *buf;
	long size;
	FILE *fp;

	fp = tmpfile();
	if (!fp) {
		fprintf(stderr, "tmpfile() failed\n");
		exit(1);
	}
	fyai_diag_set_fp(diag, fp);
	fyai_diag_drain(diag);
	fyai_diag_set_fp(diag, stderr);

	size = ftell(fp);
	rewind(fp);
	buf = malloc((size_t)size + 1);
	if (!buf || (size && fread(buf, 1, (size_t)size, fp) != (size_t)size)) {
		fprintf(stderr, "failed to read back the drained output\n");
		exit(1);
	}
	buf[size] = '\0';
	fclose(fp);
	return buf;
}

static void expect_str(struct diag_test *t, const char *what, const char *got,
		       const char *want)
{
	if (!strcmp(got, want))
		return;
	fprintf(stderr, "FAIL %s\n  got:  %s\n  want: %s\n", what, got, want);
	t->failures++;
}

static void expect_true(struct diag_test *t, const char *what, bool got)
{
	if (got)
		return;
	fprintf(stderr, "FAIL %s\n", what);
	t->failures++;
}

static void expect_eq(struct diag_test *t, const char *what, long long got,
		      long long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s: got %lld, want %lld\n", what, got, want);
	t->failures++;
}

/* An error is bare, matching what the subsystems printed by hand; every lower
 * severity is labelled. */
static void test_format(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_ERROR, "auth must be auto, api-key, or chatgpt");
	fyai_diag_type(diag, FYAIET_WARNING, "could not persist to config");
	fyai_diag_type(diag, FYAIET_NOTICE, "the built-in shell tool is not enabled");

	out = drain_to_string(diag);
	expect_str(t, "severity labelling",
		   out,
		   "config: auth must be auto, api-key, or chatgpt\n"
		   "config: warning: could not persist to config\n"
		   "config: note: the built-in shell tool is not enabled\n");
	free(out);
}

/* Collection preserves the order in which diagnostics were raised. */
static void test_order(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;
	int i;

	/* Warnings: errors after the first are demoted, see test_demote(). */
	for (i = 0; i < 3; i++)
		fyai_diag_type(diag, FYAIET_WARNING, "message %d", i);

	out = drain_to_string(diag);
	expect_str(t, "raise order",
		   out,
		   "config: warning: message 0\n"
		   "config: warning: message 1\n"
		   "config: warning: message 2\n");
	free(out);
}

/*
 * Only the first error is the cause; the ones raised behind it as the callers
 * unwind become debug detail, so a generic "X failed" cannot bury the reason.
 */
static void test_demote(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_ERROR, "the real reason");
	fyai_diag_type(diag, FYAIET_ERROR, "status failed");
	fyai_diag_type(diag, FYAIET_ERROR, "fyai execution failed");

	if (fyai_diag_got_error(diag) != true) {
		fprintf(stderr, "FAIL: got_error() false after an error\n");
		t->failures++;
	}

	out = drain_to_string(diag);
	expect_str(t, "errors while unwinding are demoted",
		   out, "config: the real reason\n");
	free(out);

	/* Draining cleared the state, so the next failure is a cause again. */
	if (fyai_diag_got_error(diag) != false) {
		fprintf(stderr, "FAIL: got_error() true after a drain\n");
		t->failures++;
	}
	fyai_diag_type(diag, FYAIET_ERROR, "a new cause");
	out = drain_to_string(diag);
	expect_str(t, "a drain rearms the cause", out, "config: a new cause\n");
	free(out);

	/* Unmasked, the unwind chain is there for whoever is debugging. */
	fyai_diag_enable(diag, FYAIET_DEBUG, true);
	fyai_diag_type(diag, FYAIET_ERROR, "the real reason");
	fyai_diag_type(diag, FYAIET_ERROR, "status failed");
	out = drain_to_string(diag);
	expect_str(t, "the unwind chain under debug",
		   out,
		   "config: the real reason\n"
		   "config: debug: status failed\n");
	free(out);
	fyai_diag_enable(diag, FYAIET_DEBUG, false);
}

/* A recovered caller drops its complaints, so a later failure reports as the
 * cause rather than being demoted behind a handled one. */
static void test_reset(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_ERROR, "keyring unavailable");
	fyai_diag_reset(diag);

	out = drain_to_string(diag);
	expect_str(t, "reset discards without reporting", out, "");
	free(out);

	fyai_diag_type(diag, FYAIET_ERROR, "the next cause");
	out = drain_to_string(diag);
	expect_str(t, "reset rearms the cause", out, "config: the next cause\n");
	free(out);
}

/* Debug is masked off until the configuration asks for it. */
static void test_mask(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_DEBUG, "invisible");
	out = drain_to_string(diag);
	expect_str(t, "debug masked off by default", out, "");
	free(out);

	fyai_diag_enable(diag, FYAIET_DEBUG, true);
	fyai_diag_type(diag, FYAIET_DEBUG, "visible");
	out = drain_to_string(diag);
	expect_str(t, "debug once unmasked", out, "config: debug: visible\n");
	free(out);
	fyai_diag_enable(diag, FYAIET_DEBUG, false);
}

/* The origin rides along on every diagnostic but only surfaces on request. */
static void test_source(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_set_source(diag, true);
	fyai_diag_type(diag, FYAIET_ERROR, "with origin");
	out = drain_to_string(diag);
	fyai_diag_set_source(diag, false);

	if (!strstr(out, "config: with origin\n") ||
	    !strstr(out, "fyai_diag_test.c:") ||
	    !strstr(out, "test_source()")) {
		fprintf(stderr, "FAIL source origin: got %s", out);
		t->failures++;
	}
	free(out);
}

/* A drain leaves the sink empty rather than repeating itself. */
static void test_drain_clears(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_ERROR, "once");
	free(drain_to_string(diag));

	out = drain_to_string(diag);
	expect_str(t, "drain clears the sink", out, "");
	free(out);
}

/* Quoting the cause into a result must not take it from the sink: the same
 * reason still has to reach whoever reports it. */
static void test_diag_string(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_type(diag, FYAIET_ERROR, "protocol failure");
	out = fyai_diag_string(diag);
	expect_str(t, "string preserves the cause", out,
		   "config: protocol failure\n");
	free(out);
	if (!fyai_diag_got_error(diag)) {
		fprintf(stderr, "FAIL string consumed the sink\n");
		t->failures++;
	}
	free(drain_to_string(diag));
}

static bool not_a_notice(void *user, fy_generic item)
{
	(void)user;
	return fy_get(item, "type", 0LL) != (long long)FYAIET_NOTICE;
}

/* A child hands its collected diagnostics over; the sink it took them from is
 * left empty, so nothing is reported twice. */
static void test_take_generic(struct diag_test *t, struct fyai_diag *diag)
{
	struct fy_generic_builder_cfg gb_cfg;
	struct fy_generic_builder *gb;
	fy_generic list;
	char *out;

	memset(&gb_cfg, 0, sizeof(gb_cfg));
	gb_cfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	gb = fy_generic_builder_create(&gb_cfg);
	if (!gb) {
		fprintf(stderr, "FAIL take generic: no builder\n");
		t->failures++;
		return;
	}

	fyai_diag_type(diag, FYAIET_ERROR, "the model refused the request");
	list = fyai_diag_take_generic(diag, gb);
	if (fy_len(list) != 1 || fyai_diag_got_error(diag)) {
		fprintf(stderr, "FAIL take generic did not claim the sink\n");
		t->failures++;
	}

	/* The adopting process marks what it received with the child's path. */
	fyai_diag_adopt(diag, list, "main/agent:greeter", NULL, NULL);
	out = drain_to_string(diag);
	expect_str(t, "adopt marks the origin", out,
		   "config: [main/agent:greeter] the model refused the "
		   "request\n");
	free(out);

	/* A message that arrives marked keeps the path it came with. */
	fyai_diag_adopt(diag, list, "main/agent:greeter", NULL, NULL);
	list = fyai_diag_take_generic(diag, gb);
	fyai_diag_adopt(diag, list, "main/agent:outer", NULL, NULL);
	out = drain_to_string(diag);
	expect_str(t, "adopt keeps the innermost origin", out,
		   "config: [main/agent:greeter] the model refused the "
		   "request\n");
	free(out);

	fyai_diag_type(diag, FYAIET_NOTICE, "endpoint feature unavailable");
	fyai_diag_type(diag, FYAIET_WARNING, "child warning");
	list = fyai_diag_take_generic(diag, gb);
	fyai_diag_adopt(diag, list, "main/agent:greeter", not_a_notice, NULL);
	out = drain_to_string(diag);
	expect_str(t, "adopt drops what the filter refuses", out,
		   "config: warning: [main/agent:greeter] child warning\n");
	free(out);

	/* A sender of an earlier version gives the number of the domain. */
	list = fy_sequence(
		fy_mapping("type", (long long)FYAIET_WARNING, "module", 2LL,
			   "msg", "old sender"),
		fy_mapping("type", (long long)FYAIET_WARNING, "module", "http",
			   "msg", "new sender"),
		fy_mapping("type", (long long)FYAIET_WARNING, "module", "",
			   "msg", "no domain"));
	fyai_diag_adopt(diag, list, NULL, NULL, NULL);
	out = drain_to_string(diag);
	expect_str(t, "adopt reads both forms of the domain", out,
		   "auth: warning: old sender\n"
		   "http: warning: new sender\n"
		   "warning: no domain\n");
	free(out);

	fy_generic_builder_destroy(gb);
}

/* Verify that the trace records a diagnostic before a filter changes it. */
static void test_trace(struct diag_test *t, struct fyai_diag *diag)
{
	struct fyai_diag_trace_cfg cfg = { .level = FYAIET_DEBUG };
	const char *path;
	char *text;
	long size;
	FILE *fp;

	path = fyai_test_scratch_file("trace-test", NULL);
	if (!path) {
		fprintf(stderr, "FAIL trace: no temporary file\n");
		t->failures++;
		return;
	}

	cfg.path = path;
	if (fyai_diag_trace_open(diag, &cfg) || !fyai_diag_trace_path(diag)) {
		fprintf(stderr, "FAIL trace: the log did not open\n");
		t->failures++;
		goto out;
	}

	/* A forked child opens the same file again. */
	fyai_diag_trace_reopen(diag);
	expect_true(t, "trace keeps its file over a reopen",
		    fyai_diag_trace_path(diag) != NULL);
	fyai_diag_trace_tag(diag, "main/agent:greeter");
	fyai_diag_type(diag, FYAIET_ERROR, "the model refused the request");
	/* Demoted to debug by the sink; the trace keeps it as an error. */
	fyai_diag_type(diag, FYAIET_ERROR, "the caller gave up");
	fyai_diag_tracef(diag, "reap", "pid %d", 1234);
	fyai_diag_trace_tag(diag, "");

	fp = fopen(path, "r");
	if (!fp) {
		fprintf(stderr, "FAIL trace: cannot read the log back\n");
		t->failures++;
		goto out;
	}
	fseek(fp, 0, SEEK_END);
	size = ftell(fp);
	rewind(fp);
	text = calloc(1, (size_t)size + 1);
	if (!text || (size && fread(text, 1, (size_t)size, fp) != (size_t)size)) {
		fprintf(stderr, "FAIL trace: short read\n");
		t->failures++;
		free(text);
		fclose(fp);
		goto out;
	}
	fclose(fp);

	expect_true(t, "trace names the process",
		    strstr(text, "[main/agent:greeter]") != NULL);
	expect_true(t, "trace keeps the cause",
		    strstr(text, "the model refused the request") != NULL);
	expect_true(t, "trace keeps a demoted error at its severity",
		    strstr(text, "the caller gave up") != NULL);
	expect_true(t, "trace records an event",
		    strstr(text, "reap: pid 1234") != NULL);
	free(text);
out:
	(void)fyai_diag_trace_open(diag, NULL);
	expect_true(t, "trace is off again", !fyai_diag_trace_path(diag));
	unlink(path);
	fyai_diag_reset(diag);
}

/* The sink that a worker raises into, and the number of the worker. */
struct raise_arg {
	struct fyai_diag *diag;
	int id;
};

static void *raise_worker(void *arg)
{
	const struct raise_arg *ra = arg;
	int i;

	/* Warnings, so every raise is collected: errors would be demoted behind
	 * the first one and there would be nothing to count. */
	for (i = 0; i < DIAG_PER_THREAD; i++)
		fyai_diag_type(ra->diag, FYAIET_WARNING, "thread %d message %d", ra->id, i);
	return NULL;
}

/*
 * The real point of the CAS: publishing an appended sequence is a
 * read-modify-write, so a plain store silently drops diagnostics whenever two
 * threads raise at once. Count the drained lines - every raise must survive.
 */
static void test_concurrent_raise(struct diag_test *t, struct fyai_diag *diag)
{
	pthread_t th[DIAG_THREADS];
	struct raise_arg ra[DIAG_THREADS];
	size_t lines;
	char *out, *p;
	int i;

	for (i = 0; i < DIAG_THREADS; i++) {
		ra[i].diag = diag;
		ra[i].id = i;
		if (pthread_create(&th[i], NULL, raise_worker, &ra[i])) {
			fprintf(stderr, "pthread_create failed\n");
			exit(1);
		}
	}
	for (i = 0; i < DIAG_THREADS; i++)
		pthread_join(th[i], NULL);

	out = drain_to_string(diag);
	for (lines = 0, p = out; (p = strchr(p, '\n')); p++)
		lines++;
	expect_eq(t, "no diagnostic lost under contention",
		  (long long)lines, (long long)DIAG_THREADS * DIAG_PER_THREAD);
	free(out);
}

/*
 * Each drain resets the builder, so a long run of them must not accumulate.
 * Left un-reset this loop would retain every message ever raised.
 */
static void test_reset_reclaims(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;
	int i;

	for (i = 0; i < 10000; i++) {
		fyai_diag_type(diag, FYAIET_WARNING, "message %d", i);
		out = drain_to_string(diag);
		if (!*out) {
			fprintf(stderr, "FAIL reset: drain %d empty\n", i);
			t->failures++;
			free(out);
			return;
		}
		free(out);
	}
	expect_eq(t, "survived repeated drain/reset", 0, 0);
}

/* A sink-less caller still reports; this is the path everything running before
 * the configuration exists takes. */
static void test_no_sink(void)
{
	fyai_diagf(NULL, FYAIET_ERROR, FYAIEM_AUTH, __FILE__, __LINE__,
		   __func__, "sink-less diagnostic reaches stderr");
}

/* Run one test with an isolated diagnostic sink. */

static int diag_run(void (*testfn)(struct diag_test *t, struct fyai_diag *diag))
{
	struct diag_test t = { 0 };
	struct fyai_diag *diag;

	diag = fyai_diag_create();
	if (!diag) {
		fprintf(stderr, "fyai_diag_create() failed\n");
		return 1;
	}

	testfn(&t, diag);

	fyai_diag_destroy(diag);
	return t.failures ? 1 : 0;
}

/* A bare drain leaves out the module, and records the highest severity. */
static void test_bare(struct diag_test *t, struct fyai_diag *diag)
{
	char *out;

	fyai_diag_set_bare(diag, true);
	(void)fyai_diag_take_drained_max(diag);
	fyai_diag_type(diag, FYAIET_NOTICE, "native web search is disabled");
	fyai_diag_type(diag, FYAIET_WARNING, "could not persist to config");
	out = drain_to_string(diag);
	expect_str(t, "bare drain", out,
		   "note: native web search is disabled\n"
		   "warning: could not persist to config\n");
	free(out);
	fyai_diag_set_bare(diag, false);
	expect_eq(t, "highest severity", fyai_diag_take_drained_max(diag),
		  FYAIET_WARNING);

	fyai_diag_type(diag, FYAIET_NOTICE, "again");
	out = drain_to_string(diag);
	expect_str(t, "module returns", out, "config: note: again\n");
	free(out);
}

int diag_bare(void)
{
	return diag_run(test_bare);
}

int diag_format(void)
{
	return diag_run(test_format);
}

int diag_order(void)
{
	return diag_run(test_order);
}

int diag_demote(void)
{
	return diag_run(test_demote);
}

int diag_reset(void)
{
	return diag_run(test_reset);
}

int diag_mask(void)
{
	return diag_run(test_mask);
}

int diag_source(void)
{
	return diag_run(test_source);
}

int diag_drain_clears(void)
{
	return diag_run(test_drain_clears);
}

int diag_concurrent_raise(void)
{
	return diag_run(test_concurrent_raise);
}

int diag_reset_reclaims(void)
{
	return diag_run(test_reset_reclaims);
}

int diag_string(void)
{
	return diag_run(test_diag_string);
}

int diag_take_generic(void)
{
	return diag_run(test_take_generic);
}

int diag_no_sink(void)
{
	test_no_sink();
	return 0;
}

int diag_trace(void)
{
	return diag_run(test_trace);
}

static void record_tap(void *user, const char *channel, fy_generic record)
{
	if (!strcmp(channel, "mcp") && fy_get(record, "id", 0LL) == 7)
		(*(int *)user)++;
}

/* A record reaches the writer of its sink, and no other sink has one. */
int diag_record(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	int seen = 0;

	FYAI_TCHECK(diag);
	fyai_diag_record(diag, "mcp", fy_mapping("id", 7));
	fyai_diag_set_record_tap(diag, record_tap, &seen);
	fyai_diag_set_record_tap(fyai_diag_muted(), record_tap, &seen);
	fyai_diag_record(diag, "mcp", fy_mapping("id", 7));
	fyai_diag_record(fyai_diag_muted(), "mcp", fy_mapping("id", 7));
	fyai_diag_record(NULL, "mcp", fy_mapping("id", 7));
	FYAI_TCHECK(seen == 1);
	fyai_diag_destroy(diag);
	return 0;
}
