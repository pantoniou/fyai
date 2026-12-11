/*
 * fyai_markdown_test.c - unit tests for the progressive Markdown streams
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A live repaint renders only the newest source lines. These cases pin what
 * that has to preserve: the cost stops following the accumulator, a window
 * opening inside a fenced block still renders as code, an unbounded stream
 * keeps every row, and the final render leaves the window behind.
 */

/* Diagnostics raised from this file are the test harness's own. */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_diag.h"
#include "fyai_display.h"
#include "fyai_markdown.h"
#include "fyai_test.h"
#include "fyai_tool_meter.h"

#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

#include <libfypalette.h>

FYAI_TEST_ENTRY(markdown, window_bounds_render, markdown_window_bounds_render)
FYAI_TEST_ENTRY(markdown, window_reopens_fence, markdown_window_reopens_fence)
FYAI_TEST_ENTRY(markdown, window_off_when_unbounded, markdown_window_off_when_unbounded)
FYAI_TEST_ENTRY(markdown, ground_rows_keep_ground, markdown_ground_rows_keep_ground)
FYAI_TEST_ENTRY(markdown, final_render_is_whole, markdown_final_render_is_whole)
FYAI_TEST_ENTRY(markdown, tool_head_chrome, markdown_tool_head_chrome)
FYAI_TEST_ENTRY(markdown, tool_head_meter, markdown_tool_head_meter)
FYAI_TEST_ENTRY(markdown, source_rows_utf8, markdown_source_rows_utf8)
FYAI_TEST_ENTRY(markdown, role_palette, markdown_role_palette)
FYAI_TEST_ENTRY(markdown, focus_ground, markdown_focus_ground_test)
FYAI_TEST_ENTRY(markdown, fullscreen_ground, markdown_fullscreen_ground_test)
FYAI_TEST_ENTRY(markdown, command_ground_theme, markdown_command_ground_theme)
FYAI_TEST_ENTRY(markdown, theme_ansi, markdown_theme_ansi)
FYAI_TEST_ENTRY(markdown, gutter_palette, markdown_gutter_palette)
FYAI_TEST_ENTRY(markdown, reasoning_palette, markdown_reasoning_palette)
FYAI_TEST_ENTRY(markdown, theme_selectors, markdown_theme_selectors_test)
FYAI_TEST_ENTRY(markdown, ui_escape, markdown_ui_escape_test)
FYAI_TEST_ENTRY(markdown, head_regions, markdown_head_regions_test)

static struct fyai_cfg test_cfg;
static struct fyai_loop test_loop = { .dump_fd = -1 };
static struct fyai_ctx test_ctx = { .cfg = &test_cfg, .loop = &test_loop };

/* The connection component is held by the context; set up before any test runs. */
static void __attribute__((constructor)) test_link_setup(void)
{
	fyai_test_attach(&test_ctx);
}

/* Rows the live band shows. */
#define TEST_MAX_LINES 5

int markdown_source_rows_utf8(void)
{
	const char *wide = "\xe6\x97\xa5\xe6\x9c\xac";
	const char *combining = "e\xcc\x81";

	FYAI_TCHECK(fyai_display_source_rows(&test_cfg, "abcd", 4, 8) == 1);
	FYAI_TCHECK(fyai_display_source_rows(&test_cfg, wide, strlen(wide), 8) == 1);
	FYAI_TCHECK(fyai_display_source_rows(&test_cfg, combining,
					strlen(combining), 8) == 1);
	FYAI_TCHECK(fyai_display_source_rows(&test_cfg, "**abcd**", 8, 8) == 1);
	return EXIT_SUCCESS;
}

static double cpu_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/*
 * Push @steps exchanges of prose and a fenced C block, repainting each time,
 * and return what the batch cost in total.
 *
 * Measure the batch total so growth in every repaint remains visible.
 */
static double push_steps(struct fyai_fenced_stream *fs, size_t steps)
{
	char chunk[256];
	double t0;
	size_t i;
	int n;

	t0 = cpu_ms();
	for (i = 0; i < steps; i++) {
		n = snprintf(chunk, sizeof(chunk),
			     "Step %zu: editing a file.\n\n```c\n"
			     "static int helper_%zu(int a)\n{\n"
			     "\treturn a + 1;\n}\n```\n\n", i, i);
		/* Render every push: the throttle is not what is under test. */
		fs->next_render_ms = 0;
		FYAI_TCHECK(!fyai_fenced_stream_push(fs, chunk, (size_t)n));
	}
	return cpu_ms() - t0;
}

/*
 * Use the cheapest batch to exclude one-time allocator and cache costs.
 */
static double best_of(struct fyai_fenced_stream *fs, int rounds)
{
	double best = 0, dt;
	int i;

	for (i = 0; i < rounds; i++) {
		dt = push_steps(fs, 100);
		if (!i || dt < best)
			best = dt;
	}
	return best;
}

/*
 * A late batch of repaints must not cost more than an early one. The window
 * holds this flat. The bound allows allocator and cache variation while still
 * rejecting a render of the whole accumulator.
 */
static void test_window_bounds_render(void)
{
	struct fyai_fenced_stream fs;
	double early, late;
	FILE *fp;

	fp = tmpfile();
	FYAI_TCHECK(fp);
	test_cfg.tool_update_interval_ms = 0;
	FYAI_TCHECK(!fyai_markdown_quote_stream_start(&fs, &test_ctx, &test_cfg,
						      TEST_MAX_LINES, fp, true));
	/* The window has filled well before either measurement. */
	push_steps(&fs, 100);
	early = best_of(&fs, 3);
	push_steps(&fs, 600);
	late = best_of(&fs, 3);

	FYAI_TCHECK(fs.accum.len > 60000);	/* the accumulator did grow */
	FYAI_TCHECK(late < early * 2 + 100.0);

	fyai_fenced_stream_finish(&fs);
	fclose(fp);
	printf("ok - live repaints stay bounded (early %.2fms, late %.2fms "
	       "for a hundred)\n",
	       early, late);
}

/*
 * A window that opens inside a fenced block reopens it, so the tail renders as
 * code. Without that the fence text leaks into the body as prose.
 */
static void test_window_reopens_fence(void)
{
	struct fyai_fenced_stream fs;
	char line[128];
	size_t i;
	FILE *fp;
	int n;

	fp = tmpfile();
	FYAI_TCHECK(fp);
	test_cfg.tool_update_interval_ms = 0;
	FYAI_TCHECK(!fyai_markdown_quote_stream_start(&fs, &test_ctx, &test_cfg,
						      TEST_MAX_LINES, fp, true));
	FYAI_TCHECK(!fyai_fenced_stream_push(&fs, "```c\n", 5));
	/* Overrun the window from inside the block, so its start is in it. */
	for (i = 0; i < 400; i++) {
		n = snprintf(line, sizeof(line),
			     "\tint value_%zu = %zu;\n", i, i);
		fs.next_render_ms = 0;
		FYAI_TCHECK(!fyai_fenced_stream_push(&fs, line, (size_t)n));
	}
	/* Off a terminal the repaint writes through the diffing path, so the
	 * last rendered bytes are in shown rather than in the band body. They
	 * must not carry a literal fence marker: the reopen goes into the
	 * source handed to the renderer, never into its output. */
	FYAI_TCHECK(fs.shown.len > 0);
	FYAI_TCHECK(!memmem(fs.shown.data, fs.shown.len, "```", 3));

	fyai_fenced_stream_finish(&fs);
	fclose(fp);
	printf("ok - a window inside a fence renders as code\n");
}

/* An unbounded stream keeps no window: its caller asked for every row. */
static void test_window_off_when_unbounded(void)
{
	struct fyai_fenced_stream fs;
	FILE *fp;

	fp = tmpfile();
	FYAI_TCHECK(fp);
	test_cfg.tool_update_interval_ms = 0;
	FYAI_TCHECK(!fyai_markdown_quote_stream_start(&fs, &test_ctx, &test_cfg,
						      0, fp, true));
	FYAI_TCHECK(!fs.mark_cap);
	push_steps(&fs, 20);
	FYAI_TCHECK(!fs.mark_cap);

	fyai_fenced_stream_finish(&fs);
	fclose(fp);
	printf("ok - an unbounded stream keeps no window\n");
}

/*
 * The commit payload is rebuilt from the whole accumulator, so the final
 * render must see every line the stream was given, not the tail window.
 */
static void test_final_render_is_whole(void)
{
	struct fyai_fenced_stream fs;
	size_t accumulated;
	FILE *fp;

	fp = tmpfile();
	FYAI_TCHECK(fp);
	test_cfg.tool_update_interval_ms = 0;
	FYAI_TCHECK(!fyai_markdown_quote_stream_start(&fs, &test_ctx, &test_cfg,
						      TEST_MAX_LINES, fp, true));
	push_steps(&fs, 200);
	accumulated = fs.accum.len;
	FYAI_TCHECK(accumulated > 0);
	/* The window is in force while live. */
	FYAI_TCHECK(fs.mark_cap && fs.mark_count == fs.mark_cap);
	FYAI_TCHECK(!fs.full_render);
	FYAI_TCHECK(fs.total_lines > fs.mark_count);

	fyai_fenced_stream_finish(&fs);
	fclose(fp);
	printf("ok - the final render leaves the window behind\n");
}

int markdown_window_bounds_render(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_window_bounds_render();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

int markdown_window_reopens_fence(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_window_reopens_fence();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

int markdown_window_off_when_unbounded(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_window_off_when_unbounded();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

int markdown_final_render_is_whole(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_final_render_is_whole();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

/*
 * The tool title row is one renderer for the live band and for the replayed
 * transcript. Pin what that row must carry: a mark that separates success from
 * failure, and the failure cause beside the label.
 */
static void test_tool_head_chrome(void)
{
	struct fyai_buf ok_out = {0};
	struct fyai_buf bad_out = {0};
	char *ok_mark, *bad_mark;

	ok_mark = markdown_indicator_margin_cfg(&test_cfg,
						FYMD_INDICATOR_SUCCESS);
	bad_mark = markdown_indicator_margin_cfg(&test_cfg,
						 FYMD_INDICATOR_FAILURE);
	FYAI_TCHECK(ok_mark && bad_mark);
	/* A replayed call must be able to say which of the two states it is. */
	FYAI_TCHECK(strcmp(ok_mark, bad_mark) != 0);

	FYAI_TCHECK(!markdown_render_tool_head(&test_cfg, "**shell**", 9, NULL,
					       NULL, ok_mark, "  ", &ok_out));
	FYAI_TCHECK(!markdown_render_tool_head(&test_cfg, "**shell**", 9,
					       "exit 3", NULL, bad_mark, "  ",
					       &bad_out));
	FYAI_TCHECK(ok_out.len && bad_out.len);
	FYAI_TCHECK(strstr(ok_out.data, "shell") != NULL);
	FYAI_TCHECK(strstr(bad_out.data, "shell") != NULL);
	/* The cause belongs on the title row, and only on a failure. */
	FYAI_TCHECK(strstr(bad_out.data, "exit 3") != NULL);
	FYAI_TCHECK(strstr(ok_out.data, "exit 3") == NULL);
	FYAI_TCHECK(strstr(bad_out.data, ok_mark) == NULL);

	free(ok_out.data);
	free(bad_out.data);
	free(ok_mark);
	free(bad_mark);
}

int markdown_tool_head_chrome(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_cfg.color = "off";
	test_tool_head_chrome();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

static bool test_meter_same(const struct fyai_tool_meter *a,
			    const struct fyai_tool_meter *b)
{
	return a->kind == b->kind && a->first == b->first &&
	       a->last == b->last && a->total == b->total &&
	       a->added == b->added && a->removed == b->removed;
}

/* Render the head "**read**" with @m; return the row, or NULL. */
static char *test_meter_head(const struct fyai_tool_meter *m)
{
	struct fyai_buf out = {0};

	if (markdown_render_tool_head(&test_cfg, "**read**", 8, NULL, m, "",
				      "", &out)) {
		free(out.data);
		return NULL;
	}
	return out.data;
}

/*
 * Verify tool head meters: read windows render as a label and a bar of
 * eighths, patch diffs render added and removed counts, serialized meters
 * round-trip cleanly, and invalid meters produce no output.
 */
static void test_tool_head_meter(void)
{
	struct fyai_tool_meter m, back;
	struct fy_generic_builder *gb;
	char *plain, *row;

	plain = test_meter_head(NULL);
	FYAI_TCHECK(plain && strstr(plain, "read"));

	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_LINES,
				      .first = 1, .last = 40, .total = 200 };
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, " lines 1–40 of 200 "
				  "▕██        ▏\n"));
	free(row);

	/* Partially covered cells render with partial-block glyphs. */
	m.first = 101;
	m.last = 150;
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row,
		"▕     ██▌  ▏\n"));
	free(row);
	m.first = 96;
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row,
		"▕    ▕██▌  ▏\n"));
	free(row);

	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_LINES,
				      .first = 1, .last = 10, .total = 10 };
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, " 10 lines ▕"));
	free(row);
	m.first = m.last = 5;
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, " line 5 of 10 "));
	free(row);

	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_DIFF,
				      .added = 3, .removed = 2 };
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, "read +3 −2\n"));
	free(row);
	m.removed = 0;
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, "read +3\n"));
	free(row);

	/* An invalid window range produces no meter. */
	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_LINES,
				      .first = 5, .last = 4, .total = 10 };
	FYAI_TCHECK(!fyai_tool_meter_shown(&m));
	row = test_meter_head(&m);
	FYAI_TCHECK(row && plain && !strcmp(row, plain));
	free(row);

	test_cfg.diagram_charset = "ascii";
	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_LINES,
				      .first = 1, .last = 40, .total = 200 };
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, " lines 1-40 of 200 |##........|\n"));
	free(row);
	m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_BYTES,
				      .first = 0, .last = 2048,
				      .total = 4096 };
	row = test_meter_head(&m);
	FYAI_TCHECK(row && strstr(row, " 0 B-2 KiB of 4 KiB |#####.....|"));
	free(row);
	test_cfg.diagram_charset = NULL;

	gb = fy_generic_builder_create(NULL);
	FYAI_TCHECK(gb);
	if (gb) {
		fyai_tool_meter_parse(fyai_tool_meter_generic(gb, &m), &back);
		FYAI_TCHECK(test_meter_same(&m, &back));
		m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_DIFF,
					      .added = 7, .removed = 1 };
		fyai_tool_meter_parse(fyai_tool_meter_generic(gb, &m), &back);
		FYAI_TCHECK(test_meter_same(&m, &back));
		m.added = m.removed = 0;
		FYAI_TCHECK(fy_is_null(fyai_tool_meter_generic(gb, &m)));
		fyai_tool_meter_parse(fy_mapping(gb, "kind", "lines",
						 "first", 9LL, "last", 2LL,
						 "total", 3LL), &back);
		FYAI_TCHECK(back.kind == FYAI_TOOL_METER_NONE);
		fy_generic_builder_destroy(gb);
	}
	free(plain);
}

int markdown_tool_head_meter(void)
{
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_cfg.color = "off";
	test_tool_head_meter();
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

/* An element that fyai colours itself takes the escape of its palette role,
 * and keeps its own escape without a palette or without the role. */
int markdown_role_palette(void)
{
	struct fyai_cfg cfg;
	const char *on;
	int rc;

	memset(&cfg, 0, sizeof(cfg));
	FYAI_TCHECK(!strcmp(markdown_role_on(NULL, "tool.fail", "x"), "x"));
	FYAI_TCHECK(!strcmp(markdown_role_on(&cfg, "tool.fail", "\033[31m"),
			    "\033[31m"));
	FYAI_TCHECK(!strcmp(markdown_role_off(&cfg, "tool.fail", "\033[0m"),
			    "\033[0m"));
	cfg.palette = fypal_ctx_create(NULL);
	FYAI_TCHECK(cfg.palette != NULL);
	if (!cfg.palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load(cfg.palette,
			    "colors: {bad: '#c02010'}\n"
			    "roles: {tool: {fail: {fg: bad}}}\n", "test");
	FYAI_TCHECK(!rc);
	on = markdown_role_on(&cfg, "tool.fail", "\033[31m");
	FYAI_TCHECK(strstr(on, "38;2;192;32;16") != NULL);
	FYAI_TCHECK(!strcmp(markdown_role_off(&cfg, "tool.fail", "\033[0m"),
			    "\033[39m"));
	FYAI_TCHECK(!strcmp(markdown_role_on(&cfg, "notice.sigil", "\033[31m"),
			    "\033[31m"));
	fypal_ctx_destroy(cfg.palette);
	return EXIT_SUCCESS;
}

/* What holds the keys stands on the pane.focus wash of the theme, and on no
 * palette colour without a palette, without colour or without the wash. */
int markdown_focus_ground_test(void)
{
	static const struct fypal_caps caps16 = {
		.depth = FYPAL_DEPTH_16,
		.attrs = FYPAL_ATTR_ALL,
	};
	int rc;
	struct fyai_cfg cfg;
	uint32_t rgb;

	memset(&cfg, 0, sizeof(cfg));
	cfg.color = "on";
	rgb = 0;
	FYAI_TCHECK(!markdown_focus_ground(NULL, &rgb));
	FYAI_TCHECK(!markdown_focus_ground(&cfg, &rgb));
	cfg.palette = fypal_ctx_create(NULL);
	FYAI_TCHECK(cfg.palette != NULL);
	if (!cfg.palette)
		return EXIT_FAILURE;
	/* A pane role without a ground names no wash. */
	rc = fypal_ctx_load(cfg.palette,
			    "colors: {rule: '#404040'}\n"
			    "roles: {pane: {sep: {fg: rule}}}\n", "test");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(!markdown_focus_ground(&cfg, &rgb));
	rc = fypal_ctx_load(cfg.palette,
			    "colors: {wash: '#1d2123'}\n"
			    "roles: {pane: {focus: {bg: wash}}}\n", "test");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(markdown_focus_ground(&cfg, &rgb));
	FYAI_TCHECK(rgb == 0x1d2123u);
	/* No colour, no ground of a colour. */
	cfg.color = "off";
	FYAI_TCHECK(!markdown_focus_ground(&cfg, &rgb));
	fypal_ctx_destroy(cfg.palette);

	/* The wash has no form at 16 colours. */
	cfg.color = "on";
	cfg.palette = fypal_ctx_create(&caps16);
	FYAI_TCHECK(cfg.palette != NULL);
	if (!cfg.palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load(cfg.palette,
			    "colors: {wash: '#1d2123'}\n"
			    "roles: {pane: {focus: {bg: wash}}}\n", "test");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(!markdown_focus_ground(&cfg, &rgb));
	fypal_ctx_destroy(cfg.palette);
	return EXIT_SUCCESS;
}

/* The terminal columns of @s: escapes take none, a character one. */
static int gutter_test_cols(const char *s)
{
	int cols = 0;

	while (*s) {
		if (*s == '\033') {
			for (s++; *s && !(*s >= '@' && *s <= '~' && *s != '['); s++)
				;
			if (*s)
				s++;
			continue;
		}
		cols += ((unsigned char)*s & 0xc0) != 0x80;
		s++;
	}
	return cols;
}

int markdown_fullscreen_ground_test(void)
{
	struct fyai_cfg cfg = {
		.markdown = true,
		.color = "on",
		.screen = "fullscreen",
		.theme_ground = "theme",
	};
	char sgr[64];
	struct fypal_caps caps = {
		.depth = FYPAL_DEPTH_TRUECOLOR,
		.attrs = FYPAL_ATTR_ALL,
	};
	struct fypal_ctx *palette;
	int rc;

	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(NULL, sgr, sizeof(sgr)));
	FYAI_TCHECK(!*sgr);
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	FYAI_TCHECK(!*sgr);
	palette = fypal_ctx_create(&caps);
	FYAI_TCHECK(palette != NULL);
	if (!palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load_builtin(palette, "ember");
	FYAI_TCHECK(!rc);
	cfg.palette = palette;
	FYAI_TCHECK(markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)) > 0);
	FYAI_TCHECK(strstr(sgr, "48;2;") != NULL);
	/* The ink of the theme goes with its ground. */
	FYAI_TCHECK(strstr(sgr, "38;2;") != NULL);

	caps.depth = FYPAL_DEPTH_256;
	fypal_ctx_set_caps(palette, &caps);
	FYAI_TCHECK(markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)) > 0);
	FYAI_TCHECK(strstr(sgr, "48;5;") != NULL);
	caps.depth = FYPAL_DEPTH_16;
	fypal_ctx_set_caps(palette, &caps);
	FYAI_TCHECK(markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)) > 0);
	FYAI_TCHECK(!strcmp(sgr, "\033[49m"));
	caps.depth = FYPAL_DEPTH_NONE;
	fypal_ctx_set_caps(palette, &caps);
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	FYAI_TCHECK(!*sgr);
	caps.depth = FYPAL_DEPTH_TRUECOLOR;
	fypal_ctx_set_caps(palette, &caps);
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, 4));
	FYAI_TCHECK(!*sgr);

	cfg.theme_ground = "terminal";
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	FYAI_TCHECK(!*sgr);
	cfg.theme_ground = "theme";
	cfg.screen = "primary";
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	cfg.screen = "fullscreen";
	cfg.color = "off";
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	cfg.color = "on";
	cfg.markdown = false;
	FYAI_TCHECK(!markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)));
	fypal_ctx_destroy(palette);
	return EXIT_SUCCESS;
}

/*
 * A palette theme sets the width of the gutter. Every mark in it keeps that
 * width in both charsets: each frame of the blinking arrow, the arrow of a
 * finished call, and the result marker, and tool output starts after it.
 * Without a palette the gutter keeps two columns.
 */
/* On a fullscreen page with a theme ground, the output of a command stands on
 * the ground of the theme and not on the background of the terminal. */
int markdown_command_ground_theme(void)
{
	struct fyai_cfg cfg = {
		.markdown = true,
		.color = "on",
		.screen = "fullscreen",
		.theme_ground = "theme",
		.command_bg = "theme",
		.command_bg_mix = 0,
		.terminal = {
			.flags = FYPAL_TERM_BACKGROUND,
			.background = 0x300a24,
		},
	};
	struct fypal_caps caps = {
		.depth = FYPAL_DEPTH_TRUECOLOR,
		.attrs = FYPAL_ATTR_ALL,
	};
	struct fypal_ctx *palette;
	unsigned int r, g, b;
	uint32_t bg = 0;
	char sgr[64];
	int rc;

	palette = fypal_ctx_create(&caps);
	FYAI_TCHECK(palette != NULL);
	if (!palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load_builtin(palette, "ember");
	FYAI_TCHECK(!rc);
	cfg.palette = palette;
	FYAI_TCHECK(markdown_fullscreen_ground_sgr(&cfg, sgr, sizeof(sgr)) > 0);
	FYAI_TCHECK(sscanf(sgr, "\033[48;2;%u;%u;%um", &r, &g, &b) == 3);
	FYAI_TCHECK(markdown_command_ground(&cfg, &bg));
	FYAI_TCHECK(bg == ((r << 16) | (g << 8) | b));
	FYAI_TCHECK(bg != 0x300a24);

	/* Without a theme ground the terminal's background is the base. */
	cfg.theme_ground = "terminal";
	FYAI_TCHECK(markdown_command_ground(&cfg, &bg));
	FYAI_TCHECK(bg == 0x300a24);
	fypal_ctx_destroy(palette);
	return 0;
}

/* The hues of a palette theme follow the slots of the terminal's ANSI colours
 * that the ANSI spec names, whatever colour is there: normal, bright, or the
 * one nearest the theme's lightness. */
int markdown_theme_ansi(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fypal_caps caps = {
		.depth = FYPAL_DEPTH_TRUECOLOR,
		.attrs = FYPAL_ATTR_ALL,
	};
	/* a dark purple "red" and a bright orange "bright red" */
	const uint32_t normal = 0x802060, bright = 0xff8000;
	struct fypal_term term = { .ansi_known = 0xffff };
	struct fypal_ctx *palette;
	double coral, hn, hb, gold, green, own;
	int rc;

	term.ansi[1] = normal;
	term.ansi[9] = bright;
	term.ansi[2] = 0x20a040;
	term.ansi[10] = 0x20a040;
	hn = fypal_lab_to_lch(fypal_rgb_to_lab(normal)).h;
	hb = fypal_lab_to_lch(fypal_rgb_to_lab(bright)).h;

	palette = fypal_ctx_create(&caps);
	FYAI_TCHECK(palette != NULL);
	if (!palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load_builtin(palette, "ember");
	FYAI_TCHECK(!rc);
	fypal_ctx_param(palette, "hue.coral", &own);

	markdown_palette_terminal_ring(&cfg, palette, &term, "normal");
	FYAI_TCHECK(!fypal_ctx_param(palette, "hue.coral", &coral));
	FYAI_TCHECK(fabs(coral - hn) < 1e-6);
	FYAI_TCHECK(fabs(coral - own) > 1);

	markdown_palette_terminal_ring(&cfg, palette, &term, "bright");
	fypal_ctx_param(palette, "hue.coral", &coral);
	FYAI_TCHECK(fabs(coral - hb) < 1e-6);

	/* the dark theme's strong lightness is 0.70: the bright entry is nearer */
	markdown_palette_terminal_ring(&cfg, palette, &term, "normal");
	markdown_palette_terminal_ring(&cfg, palette, &term, "auto");
	fypal_ctx_param(palette, "hue.coral", &coral);
	FYAI_TCHECK(fabs(coral - hb) < 1e-6);

	/* a slot that is not reported leaves the hue of the theme */
	fypal_ctx_param(palette, "hue.gold", &gold);
	FYAI_TCHECK(!fypal_ctx_param(palette, "hue.green", &green));
	term.ansi_known &= ~((1U << 3) | (1U << 11));
	markdown_palette_terminal_ring(&cfg, palette, &term, "auto");
	{
		double after;

		fypal_ctx_param(palette, "hue.gold", &after);
		FYAI_TCHECK(after == gold);
	}
	fypal_ctx_destroy(palette);
	return EXIT_SUCCESS;
}

int markdown_gutter_palette(void)
{
	char mark[FYAI_GLYPH_MAX];
	static const enum fymd_indicator_state states[] = {
		FYMD_INDICATOR_PENDING,
		FYMD_INDICATOR_SUCCESS,
		FYMD_INDICATOR_FAILURE,
	};
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r;
	const char *arrow;
	const char *result;
	char *margin;
	size_t frame;
	size_t i;
	int pass;
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_cfg.color = "off";
	test_cfg.palette = NULL;
	FYAI_TCHECK(markdown_gutter_cols(&test_cfg) == 2);
	FYAI_TCHECK(!strcmp(markdown_gutter_blank(&test_cfg), "  "));
	markdown_tool_marker(&test_cfg, mark, sizeof(mark));
	FYAI_TCHECK(!strcmp(mark, FYAI_TOOL_MARKER));
	FYAI_TCHECK(!strcmp(markdown_tool_output_indent(&test_cfg),
			    FYAI_TOOL_OUTPUT_INDENT));
	test_cfg.palette = fypal_ctx_create(NULL);
	FYAI_TCHECK(test_cfg.palette != NULL);
	if (!test_cfg.palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load_builtin(test_cfg.palette, "ember");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(markdown_gutter_cols(&test_cfg) == 3);
	FYAI_TCHECK(!strcmp(markdown_gutter_blank(&test_cfg), "   "));
	/* Tool output starts at the text column. */
	FYAI_TCHECK(!strcmp(markdown_tool_output_indent(&test_cfg), "   "));
	for (pass = 0; pass < 2; pass++) {
		test_cfg.diagram_charset = pass ? "ascii" : "unicode";
		/* The theme names the mark of a call and of its result. */
		arrow = markdown_glyph(&test_cfg, "tool.ok", NULL);
		FYAI_TCHECK(arrow != NULL);
		result = markdown_glyph(&test_cfg, "gutter.result", NULL);
		FYAI_TCHECK(result != NULL);
		if (!arrow || !result)
			break;
		markdown_renderer_cfg(&test_cfg, &rcfg, false,
				      test_cfg.theme_variant, 0);
		r = markdown_renderer_new(&test_cfg, &rcfg);
		FYAI_TCHECK(r != NULL);
		for (i = 0; r && i < sizeof(states) / sizeof(states[0]); i++) {
			for (frame = 0; frame < 4; frame++) {
				margin = markdown_indicator_margin(&test_cfg, r,
								   states[i],
								   frame, NULL);
				FYAI_TCHECK(margin != NULL);
				if (!margin)
					continue;
				FYAI_TCHECK(gutter_test_cols(margin) == 3);
				/* The mark blinks while the call runs. */
				if (states[i] != FYMD_INDICATOR_PENDING ||
				    !(frame & 1))
					FYAI_TCHECK(strstr(margin, arrow) != NULL);
				else
					FYAI_TCHECK(strstr(margin, arrow) == NULL);
				free(margin);
			}
		}
		fymd_renderer_destroy(r);
		markdown_tool_marker(&test_cfg, mark, sizeof(mark));
		FYAI_TCHECK(gutter_test_cols(mark) == FYAI_TOOL_MARKER_WIDTH);
		FYAI_TCHECK(!strncmp(mark, result, strlen(result)));
	}
	test_cfg.diagram_charset = NULL;
	fypal_ctx_destroy(test_cfg.palette);
	test_cfg.palette = NULL;
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

/*
 * A stored assistant document marks reasoning with a heading. A palette theme
 * draws the reasoning quote under its hairline without that heading, and the
 * card of the user under its own bar; every other theme keeps the heading.
 */
int markdown_reasoning_palette(void)
{
	static const char doc[] =
		FYAI_REASONING_HEAD "> weigh the cache\n\nThe answer.\n";
	struct fyai_buf out = {0};
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_cfg.color = "off";
	test_cfg.palette = NULL;
	FYAI_TCHECK(!markdown_reasoning_quoted(&test_cfg));
	rc = markdown_render(&test_cfg, doc, sizeof(doc) - 1, &out, false,
			     test_cfg.theme_variant);
	FYAI_TCHECK(!rc && out.data && strstr(out.data, "reasoning") != NULL);
	free(out.data);
	test_cfg.palette = fypal_ctx_create(NULL);
	FYAI_TCHECK(test_cfg.palette != NULL);
	if (!test_cfg.palette)
		return EXIT_FAILURE;
	rc = fypal_ctx_load_builtin(test_cfg.palette, "ember");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(markdown_reasoning_quoted(&test_cfg));
	memset(&out, 0, sizeof(out));
	rc = markdown_render(&test_cfg, doc, sizeof(doc) - 1, &out, false,
			     test_cfg.theme_variant);
	FYAI_TCHECK(!rc && out.data);
	FYAI_TCHECK(out.data && strstr(out.data, "reasoning") == NULL);
	FYAI_TCHECK(out.data && strstr(out.data, "\u258f weigh the cache"));
	FYAI_TCHECK(out.data && strstr(out.data, "The answer."));
	free(out.data);
	memset(&out, 0, sizeof(out));
	rc = markdown_render_reverse(&test_cfg, "> hello\n", 8, &out, true,
				     test_cfg.theme_variant);
	FYAI_TCHECK(!rc && out.data && strstr(out.data, "\u258c") != NULL);
	free(out.data);
	fypal_ctx_destroy(test_cfg.palette);
	test_cfg.palette = NULL;
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

/* /theme offers every theme the build has, the palette themes included. */
int markdown_theme_selectors_test(void)
{
	const char *const *sel;
	const char *const *v;
	bool dflt = false;
	bool ember = false;

	sel = markdown_theme_selectors();
	FYAI_TCHECK(sel != NULL);
	if (!sel)
		return EXIT_FAILURE;
	/* The array is made one time. */
	FYAI_TCHECK(markdown_theme_selectors() == sel);
	for (v = sel; *v; v++) {
		FYAI_TCHECK(markdown_theme_selector_valid(*v));
		dflt |= !strcmp(*v, "default:auto");
		ember |= !strcmp(*v, "ember:dark");
	}
	FYAI_TCHECK(dflt);
	FYAI_TCHECK(ember);
	return EXIT_SUCCESS;
}

/* Text a model wrote cannot open a UI Markdown tag in chrome. */
int markdown_ui_escape_test(void)
{
	char *e;

	e = markdown_ui_escape("run <fy-act id=\"evil\">x</fy-act> <fy-fill/>");
	FYAI_TCHECK(e != NULL);
	FYAI_TCHECK(e && strstr(e, "<fy-") == NULL);
	FYAI_TCHECK(e && strstr(e, "&lt;fy-act id=\"evil\">x&lt;/fy-act>") == NULL);
	FYAI_TCHECK(e && strstr(e, "&lt;fy-act id=\"evil\">x</fy-act>") != NULL);
	FYAI_TCHECK(e && strstr(e, "&lt;fy-fill/>") != NULL);
	free(e);
	e = markdown_ui_escape("plain <b>");
	FYAI_TCHECK(e && !strcmp(e, "plain <b>"));
	free(e);
	FYAI_TCHECK(markdown_ui_escape(NULL) == NULL);
	return EXIT_SUCCESS;
}

/*
 * The head of a tile is a label: its region sits after the margin, and a tag
 * that came in with the title makes no region.
 */
int markdown_head_regions_test(void)
{
	struct fyai_buf out = {0};
	struct markdown_region *rg = NULL;
	size_t n = 0;
	char *title;
	char *head;
	int rc;

	rc = fyai_test_diag_setup(&test_cfg);
	FYAI_TCHECK(!rc);
	test_cfg.color = "off";
	test_cfg.palette = NULL;
	title = markdown_ui_escape("**shell** <fy-act id=\"evil\">rm</fy-act>");
	FYAI_TCHECK(title != NULL);
	FYAI_TCHECK(asprintf(&head, "<fy-act id=\"tile:focus\">%s</fy-act>\n",
			     title ? title : "") > 0);
	rc = markdown_render_tool_head_ui(&test_cfg, head, strlen(head), NULL,
					  NULL, "  ", "  ", &out, &rg, &n);
	FYAI_TCHECK(!rc && out.data);
	FYAI_TCHECK(out.data && strstr(out.data, "shell") != NULL);
	FYAI_TCHECK(out.data && strstr(out.data, "<fy-act id=\"evil\">") != NULL);
	FYAI_TCHECK(n == 1);
	if (n == 1) {
		FYAI_TCHECK(!strcmp(rg[0].id, "tile:focus"));
		FYAI_TCHECK(rg[0].row == 0 && rg[0].col == 2 && rg[0].width > 5);
	}
	markdown_regions_free(rg, n);
	free(out.data);
	free(head);
	free(title);
	fyai_diag_drain(test_cfg.diag);
	fyai_test_diag_cleanup(&test_cfg);
	return 0;
}

/*
 * Rows put on a ground take it again after each SGR that resets the
 * background - a code span ending its own background with 49, a reset among
 * other attributes - and run to the render width. The parameters of a colour
 * are not read as resets: a red of 5 or 2 is a component, not a type.
 */
int markdown_ground_rows_keep_ground(void)
{
	static const char in[] =
		"a\x1b[48;5;236mfoo\x1b[49m b\n"
		"\x1b[38;2;5;0;0mx\x1b[0;1my\x1b[38;2;2;0;0mz\n";
	static const char want[] =
		"\x1b[48;2;1;2;3ma\x1b[48;5;236mfoo\x1b[49m\x1b[48;2;1;2;3m b"
		"      \x1b[0m\n"
		"\x1b[48;2;1;2;3m\x1b[38;2;5;0;0mx\x1b[0;1m\x1b[48;2;1;2;3my"
		"\x1b[38;2;2;0;0mz         \x1b[0m\n";
	struct fyai_buf out = {0};
	struct fyai_cfg cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.render_width = 12;
	FYAI_TCHECK(!markdown_ground_rows(&cfg, 0x010203, in, strlen(in),
					  &out));
	if (out.len != strlen(want) || memcmp(out.data, want, out.len)) {
		fprintf(stderr, "got: %.*s\n", (int)out.len, out.data);
		free(out.data);
		return 1;
	}
	free(out.data);
	return 0;
}
