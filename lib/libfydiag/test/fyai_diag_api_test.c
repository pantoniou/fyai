/*
 * fyai_diag_api_test.c - every call of libfydiag and its edges
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "libfydiag.h"

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(diag, pending_and_errors, diag_pending_levels)
FYAI_TEST_ENTRY(diag, muted_sink, diag_muted)
FYAI_TEST_ENTRY(diag, null_sink_calls, diag_null_calls)
FYAI_TEST_ENTRY(diag, null_sink_reports, diag_null_reports)
FYAI_TEST_ENTRY(diag, destroy_drains, diag_destroy_drains)
FYAI_TEST_ENTRY(diag, drain_tap, diag_drain_tap)
FYAI_TEST_ENTRY(diag, format_item, diag_format_item)
FYAI_TEST_ENTRY(diag, check_macro, diag_check_macro)
FYAI_TEST_ENTRY(diag, parse_text, diag_parse_text)
FYAI_TEST_ENTRY(diag, trace_levels_and_lines, diag_trace_levels)
FYAI_TEST_ENTRY(diag, trace_refusals, diag_trace_refusals)
FYAI_TEST_ENTRY(diag, trace_tap, diag_trace_tap_test)

/* The records that a tap or a filter saw. */
struct seen {
	int count;
	long long types;	/* one decimal digit for each, in order */
	char text[256];
};

/* Read all of @fp from its start. The caller frees the text. */
static char *slurp(FILE *fp)
{
	char *text;
	long size;

	fflush(fp);
	fseek(fp, 0, SEEK_END);
	size = ftell(fp);
	FYAI_TCHECK(size >= 0);
	rewind(fp);
	text = calloc(1, (size_t)size + 1);
	FYAI_TCHECK(text);
	FYAI_TCHECK(fread(text, 1, (size_t)size, fp) == (size_t)size);
	return text;
}

static char *drain(struct fyai_diag *diag)
{
	FILE *fp = tmpfile();
	char *text;

	FYAI_TCHECK(fp);
	fyai_diag_set_fp(diag, fp);
	fyai_diag_drain(diag);
	fyai_diag_set_fp(diag, stderr);
	text = slurp(fp);
	fclose(fp);
	return text;
}

int diag_pending_levels(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	const char *none = NULL;
	char *out, *s;

	FYAI_TCHECK(diag);
	fyai_diag_enable(diag, FYAIET_DEBUG, true);
	fyai_diag_enable(diag, FYAIET_INFO, true);
	FYAI_TCHECK(!fyai_diag_pending(diag) && !fyai_diag_got_error(diag));
	fyai_diag_type(diag, FYAIET_DEBUG, "d");
	fyai_diag_type(diag, FYAIET_INFO, "i");
	FYAI_TCHECK(!fyai_diag_pending(diag));
	/* No error: there is no cause to quote. */
	s = fyai_diag_string(diag);
	FYAI_TCHECK(!s);
	fyai_diag_type(diag, FYAIET_NOTICE, "n");
	FYAI_TCHECK(fyai_diag_pending(diag) && !fyai_diag_got_error(diag));
	out = drain(diag);
	FYAI_TCHECK(!strcmp(out,
		"tools: debug: d\ntools: info: i\ntools: note: n\n"));
	free(out);
	FYAI_TCHECK(!fyai_diag_pending(diag));
	FYAI_TCHECK(fyai_diag_take_drained_max(diag) == FYAIET_NOTICE);
	FYAI_TCHECK(fyai_diag_take_drained_max(diag) == FYAIET_DEBUG);

	/* A severity that is turned off is not collected. */
	fyai_diag_enable(diag, FYAIET_WARNING, false);
	fyai_diag_type(diag, FYAIET_WARNING, "w");
	FYAI_TCHECK(!fyai_diag_pending(diag));
	/* No format raises nothing. */
	fyai_diagf(diag, FYAIET_ERROR, NULL, NULL, 0, NULL, none, 0);
	FYAI_TCHECK(!fyai_diag_got_error(diag));
	/* No domain, file or function. */
	fyai_diagf(diag, FYAIET_ERROR, FYAIEM_UNKNOWN, NULL, 0, NULL, "bare %d",
		   1);
	FYAI_TCHECK(fyai_diag_pending(diag) && fyai_diag_got_error(diag));
	fyai_diag_set_source(diag, true);
	out = drain(diag);
	/* No domain gives no prefix. */
	FYAI_TCHECK(!strncmp(out, "bare 1\n", 7));
	/* No file gives no origin row. */
	FYAI_TCHECK(!strstr(out, "  at "));
	free(out);
	fyai_diag_destroy(diag);
	return 0;
}

int diag_muted(void)
{
	struct fyai_diag *m = fyai_diag_muted();
	struct fy_generic_builder *gb;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct seen seen = { 0 };
	char *s;

	FYAI_TCHECK(m && m == fyai_diag_muted());
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	/* No setting takes: it is shared and never changes. */
	fyai_diag_set_source(m, true);
	FYAI_TCHECK(!fyai_diag_source(m));
	fyai_diag_set_bare(m, true);
	fyai_diag_set_fp(m, stdout);
	fyai_diag_enable(m, FYAIET_ERROR, true);
	fyai_diag_drain_tap(m, NULL, &seen);
	fyai_diag_type(m, FYAIET_ERROR, "dropped");
	FYAI_TCHECK(!fyai_diag_got_error(m) && !fyai_diag_pending(m));
	s = fyai_diag_string(m);
	FYAI_TCHECK(!s);
	FYAI_TCHECK(fy_is_invalid(fyai_diag_take_generic(m, gb)));
	FYAI_TCHECK(fyai_diag_take_drained_max(m) == FYAIET_DEBUG);
	fyai_diag_drain(m);
	fyai_diag_reset(m);
	fyai_diag_destroy(m);
	FYAI_TCHECK(fyai_diag_muted() == m);
	fy_generic_builder_destroy(gb);
	return 0;
}

int diag_null_calls(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	struct fy_generic_builder *gb;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	char *s;

	FYAI_TCHECK(diag);
	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	fyai_diag_set_bare(NULL, true);
	fyai_diag_set_source(NULL, true);
	fyai_diag_set_fp(NULL, stdout);
	fyai_diag_enable(NULL, FYAIET_ERROR, false);
	fyai_diag_drain_tap(NULL, NULL, NULL);
	fyai_diag_set_record_tap(NULL, NULL, NULL);
	fyai_diag_drain(NULL);
	fyai_diag_reset(NULL);
	fyai_diag_destroy(NULL);
	FYAI_TCHECK(!fyai_diag_source(NULL));
	FYAI_TCHECK(fyai_diag_take_drained_max(NULL) == FYAIET_DEBUG);
	FYAI_TCHECK(!fyai_diag_got_error(NULL) && !fyai_diag_pending(NULL));
	s = fyai_diag_string(NULL);
	FYAI_TCHECK(!s);
	FYAI_TCHECK(fy_is_invalid(fyai_diag_take_generic(NULL, gb)));
	FYAI_TCHECK(fy_is_invalid(fyai_diag_take_generic(diag, NULL)));
	/* A record with no channel is dropped, with a writer or not. */
	fyai_diag_record(diag, NULL, fy_invalid);
	fyai_diag_set_source(diag, true);
	FYAI_TCHECK(fyai_diag_source(diag));
	fyai_diag_set_source(diag, false);
	FYAI_TCHECK(!fyai_diag_source(diag));
	fyai_diag_destroy(diag);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* With no sink a diagnostic goes to standard error at once. */
int diag_null_reports(void)
{
	FILE *fp = tmpfile();
	int saved;
	char *out;

	FYAI_TCHECK(fp);
	fflush(stderr);
	saved = dup(STDERR_FILENO);
	FYAI_TCHECK(saved >= 0);
	FYAI_TCHECK(dup2(fileno(fp), STDERR_FILENO) >= 0);
	fyai_diag_type(NULL, FYAIET_ERROR, "no sink %s", "error");
	fyai_diag_type(NULL, FYAIET_ERROR, "a second error keeps its severity");
	fyai_diag_type(NULL, FYAIET_DEBUG, "nothing filters debug");
	/* A type outside the range has no label. */
	fyai_diagf(NULL, FYAIET_COUNT, NULL, "f.c", 3, "fn", "odd");
	fflush(stderr);
	FYAI_TCHECK(dup2(saved, STDERR_FILENO) >= 0);
	close(saved);
	out = slurp(fp);
	FYAI_TCHECK(!strcmp(out,
		"tools: no sink error\n"
		"tools: a second error keeps its severity\n"
		"tools: debug: nothing filters debug\n"
		"odd\n"));
	free(out);
	fclose(fp);
	return 0;
}

/* Nothing that was collected is dropped with its sink. */
int diag_destroy_drains(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	FILE *fp = tmpfile();
	char *out;

	FYAI_TCHECK(diag && fp);
	fyai_diag_set_fp(diag, fp);
	fyai_diag_type(diag, FYAIET_WARNING, "left over");
	fyai_diag_destroy(diag);
	out = slurp(fp);
	FYAI_TCHECK(!strcmp(out, "tools: warning: left over\n"));
	free(out);
	fclose(fp);
	return 0;
}

static void note_item(void *user, fy_generic item)
{
	fy_generic msg = fy_get(item, "msg");
	fy_generic module = fy_get(item, "module");
	fy_generic file = fy_get(item, "file");
	fy_generic func = fy_get(item, "func");
	struct seen *seen = user;
	size_t at = strlen(seen->text);

	seen->count++;
	seen->types = seen->types * 10 + fy_get(item, "type", 0LL);
	FYAI_TCHECK(fy_equal(module, "tools"));
	FYAI_TCHECK(strstr(fy_castp(&file, ""), "fyai_diag_api_test.c"));
	FYAI_TCHECK(fy_equal(func, "diag_drain_tap"));
	FYAI_TCHECK(fy_get(item, "line", 0LL) > 0);
	snprintf(seen->text + at, sizeof(seen->text) - at, "%s;",
		 fy_castp(&msg, ""));
}

int diag_drain_tap(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	struct seen seen = { 0 };
	char *out;

	FYAI_TCHECK(diag);
	fyai_diag_drain_tap(diag, note_item, &seen);
	fyai_diag_type(diag, FYAIET_WARNING, "one");
	fyai_diag_type(diag, FYAIET_ERROR, "two");
	FYAI_TCHECK(!seen.count);
	out = drain(diag);
	FYAI_TCHECK(!strcmp(out, "tools: warning: one\ntools: two\n"));
	free(out);
	FYAI_TCHECK(seen.count == 2 && seen.types == 34);
	FYAI_TCHECK(!strcmp(seen.text, "one;two;"));
	FYAI_TCHECK(fyai_diag_take_drained_max(diag) == FYAIET_ERROR);

	fyai_diag_drain_tap(diag, NULL, NULL);
	fyai_diag_type(diag, FYAIET_WARNING, "three");
	free(drain(diag));
	FYAI_TCHECK(seen.count == 2);
	fyai_diag_destroy(diag);
	return 0;
}

int diag_format_item(void)
{
	const struct {
		long long module;
		const char *want;
	} old[] = {
		{ 0, "m\n" }, { 1, "config: m\n" }, { 15, "remote: m\n" },
		{ 16, "m\n" }, { -1, "m\n" },
	};
	fy_generic item;
	FILE *fp;
	char *out;
	size_t i;

	item = fy_mapping("type", (long long)FYAIET_NOTICE, "module", "http",
			  "msg", "served", "file", "h.c", "line", 12LL,
			  "func", "serve");
	fp = tmpfile();
	FYAI_TCHECK(fp);
	fyai_diag_format_item(fp, item, false, true);
	fyai_diag_format_item(fp, item, false, false);
	fyai_diag_format_item(fp, item, true, true);
	/* A record with no message writes nothing. */
	fyai_diag_format_item(fp, fy_mapping("type", 4LL), true, true);
	out = slurp(fp);
	FYAI_TCHECK(!strcmp(out,
		"http: note: served\n"
		"note: served\n"
		"http: note: served\n  at h.c:12 serve()\n"));
	free(out);
	fclose(fp);

	/* The numbers that an earlier sender wrote for a domain. */
	for (i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
		fp = tmpfile();
		FYAI_TCHECK(fp);
		fyai_diag_format_item(fp,
			fy_mapping("type", (long long)FYAIET_ERROR,
				   "module", old[i].module, "msg", "m"),
			false, true);
		out = slurp(fp);
		FYAI_TCHECK(!strcmp(out, old[i].want));
		free(out);
		fclose(fp);
	}
	return 0;
}

static int check_positive(struct fyai_diag *diag, int v)
{
	fyai_diag_check(diag, v > 0, out, "%d is not positive", v);
	return 0;
out:
	return -1;
}

int diag_check_macro(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	char *s;

	FYAI_TCHECK(diag);
	FYAI_TCHECK(!check_positive(diag, 1));
	FYAI_TCHECK(!fyai_diag_got_error(diag));
	FYAI_TCHECK(check_positive(diag, -2) == -1);
	s = fyai_diag_string(diag);
	FYAI_TCHECK(s && !strcmp(s, "tools: -2 is not positive\n"));
	free(s);
	fyai_diag_reset(diag);
	fyai_diag_destroy(diag);
	return 0;
}

int diag_parse_text(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	char text[512], longline[200], buf[256], tiny[8];
	fy_generic v;

	gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(gb);
	/* A value that carries no diagnostic. */
	strcpy(buf, "untouched");
	FYAI_TCHECK(!fyai_diag_parse_text(fy_invalid, buf, sizeof(buf)));
	FYAI_TCHECK(!fyai_diag_parse_text(fy_value(gb, 1), buf, sizeof(buf)));
	FYAI_TCHECK(!strcmp(buf, "untouched"));

	v = fy_parse(gb, "{\"a\": 1,\n \"b\": }",
		     FYOPPF_DISABLE_DIRECTORY | FYOPPF_INPUT_TYPE_STRING |
		     FYOPPF_MODE_JSON | FYOPPF_COLLECT_DIAG, NULL);
	FYAI_TCHECK(fyai_diag_parse_text(v, buf, sizeof(buf)));
	FYAI_TCHECK(strstr(buf, " at line 2 column "));
	FYAI_TCHECK(strstr(buf, ": "));
	FYAI_TCHECK(!strstr(buf, "..."));
	FYAI_TCHECK(fyai_diag_parse_text(v, tiny, sizeof(tiny)));
	FYAI_TCHECK(strlen(tiny) == sizeof(tiny) - 1);

	/* A long line shows its end only. */
	memset(longline, 'k', sizeof(longline) - 1);
	longline[sizeof(longline) - 1] = '\0';
	snprintf(text, sizeof(text), "{\"%s\": }", longline);
	v = fy_parse(gb, (const char *)text,
		     FYOPPF_DISABLE_DIRECTORY | FYOPPF_INPUT_TYPE_STRING |
		     FYOPPF_MODE_JSON | FYOPPF_COLLECT_DIAG, NULL);
	FYAI_TCHECK(fyai_diag_parse_text(v, buf, sizeof(buf)));
	FYAI_TCHECK(strstr(buf, ": ...kkk"));
	FYAI_TCHECK(strlen(strstr(buf, "...") + 3) == 76);
	fy_generic_builder_destroy(gb);
	return 0;
}

static char *trace_text(const char *path)
{
	FILE *fp = fopen(path, "r");
	char *text;

	FYAI_TCHECK(fp);
	text = slurp(fp);
	fclose(fp);
	return text;
}

static void note_trace(const char *kind, const char *text, void *user)
{
	struct seen *seen = user;
	size_t at = strlen(seen->text);

	seen->count++;
	snprintf(seen->text + at, sizeof(seen->text) - at, "%s=%s;", kind, text);
}

int diag_trace_levels(void)
{
	struct fyai_diag_trace_cfg cfg = {
		.level = FYAIET_WARNING, .tag = "worker",
	};
	struct fyai_diag *diag = fyai_diag_create();
	const char *path;
	char *text, *p, pid[32];
	size_t lines;

	path = fyai_test_scratch_file("diag-levels", NULL);
	FYAI_TCHECK(diag && path);
	cfg.path = path;
	FYAI_TCHECK(!fyai_diag_trace_open(diag, &cfg));
	FYAI_TCHECK(!strcmp(fyai_diag_trace_path(diag), path));
	fyai_diag_type(diag, FYAIET_NOTICE, "below the level");
	fyai_diag_type(diag, FYAIET_WARNING, "two\nlines\r\n");
	fyai_diagf(diag, FYAIET_ERROR, NULL, NULL, 7, NULL, "anonymous");
	fyai_diag_tracef(diag, NULL, "kindless %d", 1);
	/* A later tag, and none. */
	fyai_diag_trace_tag(diag, NULL);
	fyai_diag_tracef(diag, "untagged", "x");
	text = trace_text(path);
	snprintf(pid, sizeof(pid), "Z %ld [worker] ", (long)getpid());
	FYAI_TCHECK(strstr(text, pid));
	FYAI_TCHECK(strstr(text, "start: pid "));
	FYAI_TCHECK(!strstr(text, "below the level"));
	FYAI_TCHECK(strstr(text, "warning tools: two lines   ("));
	FYAI_TCHECK(strstr(text, "fyai_diag_api_test.c:"));
	FYAI_TCHECK(strstr(text, " diag_trace_levels)\n"));
	FYAI_TCHECK(strstr(text, "error -: anonymous (-:7 -)\n"));
	FYAI_TCHECK(strstr(text, "trace: kindless 1\n"));
	snprintf(pid, sizeof(pid), "Z %ld untagged: x\n", (long)getpid());
	FYAI_TCHECK(strstr(text, pid));
	for (p = text, lines = 0; (p = strchr(p, '\n')); p++)
		lines++;
	FYAI_TCHECK(lines == 5);
	free(text);

	/* A second open replaces the first, and starts from debug. */
	cfg.level = FYAIET_DEBUG;
	cfg.tag = NULL;
	FYAI_TCHECK(!fyai_diag_trace_open(diag, &cfg));
	fyai_diag_type(diag, FYAIET_DEBUG, "now recorded");
	text = trace_text(path);
	FYAI_TCHECK(strstr(text, "debug tools: now recorded ("));
	free(text);
	FYAI_TCHECK(!fyai_diag_trace_open(diag, NULL));
	fyai_diag_reset(diag);
	fyai_diag_destroy(diag);
	return 0;
}

int diag_trace_refusals(void)
{
	struct fyai_diag_trace_cfg cfg = {
		.path = "/nonexistent/fyai/trace", .level = FYAIET_DEBUG,
	};
	struct fyai_diag *diag = fyai_diag_create();
	struct fyai_diag *none[] = { NULL, fyai_diag_muted() };
	size_t i;

	FYAI_TCHECK(diag);
	FYAI_TCHECK(fyai_diag_trace_open(diag, &cfg) == -1);
	FYAI_TCHECK(!fyai_diag_trace_path(diag));
	fyai_diag_tracef(diag, "lost", "nowhere to go");
	fyai_diag_trace_reopen(diag);
	FYAI_TCHECK(!fyai_diag_trace_path(diag));
	cfg.path = NULL;
	FYAI_TCHECK(!fyai_diag_trace_open(diag, &cfg));
	/* A reopen with tracing off stays off. */
	fyai_diag_trace_reopen(diag);
	FYAI_TCHECK(!fyai_diag_trace_path(diag));
	fyai_diag_destroy(diag);

	/* A sink that is missing or muted keeps no trace. */
	cfg.path = fyai_test_scratch_file("diag-none", NULL);
	FYAI_TCHECK(cfg.path);
	for (i = 0; i < 2; i++) {
		FYAI_TCHECK(fyai_diag_trace_open(none[i], &cfg) == -1);
		FYAI_TCHECK(!fyai_diag_trace_open(none[i], NULL));
		fyai_diag_trace_tag(none[i], "x");
		fyai_diag_trace_tap(none[i], note_trace, NULL);
		fyai_diag_tracef(none[i], "lost", "nowhere to go");
		fyai_diag_trace_reopen(none[i]);
		FYAI_TCHECK(!fyai_diag_trace_path(none[i]));
	}
	return 0;
}

/* The tap takes warnings, errors and events, with no trace file. */
int diag_trace_tap_test(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	struct seen seen = { 0 };

	FYAI_TCHECK(diag && !fyai_diag_trace_path(diag));
	fyai_diag_trace_tap(diag, note_trace, &seen);
	fyai_diag_type(diag, FYAIET_DEBUG, "d");
	fyai_diag_type(diag, FYAIET_INFO, "i");
	fyai_diag_type(diag, FYAIET_NOTICE, "n");
	fyai_diag_type(diag, FYAIET_WARNING, "w");
	fyai_diag_type(diag, FYAIET_ERROR, "e1");
	/* The tap sees the severity before the sink demotes it. */
	fyai_diag_type(diag, FYAIET_ERROR, "e2");
	fyai_diag_tracef(diag, "turn", "%d", 3);
	fyai_diag_tracef(diag, NULL, "plain");
	FYAI_TCHECK(!strcmp(seen.text,
		"warning=w;error=e1;error=e2;turn=3;trace=plain;"));
	fyai_diag_trace_tap(diag, NULL, NULL);
	fyai_diag_tracef(diag, "turn", "4");
	FYAI_TCHECK(seen.count == 5);
	fyai_diag_reset(diag);
	fyai_diag_destroy(diag);
	return 0;
}
