/*
 * fyai_uimodel_test.c - tests for the stores of the UI model
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_session.h"
#include "fyai_sink.h"
#include "fyai_uilog.h"
#include "fyai_uimodel.h"
#include "fyai_uiview.h"
#include "fyai_uistream.h"
#include "fyai_scratch.h"
#include "fyai_uitranscript.h"
#include "fyai_uiwork.h"
#include "fyai_test.h"

#include "fyai_test_diag.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(uimodel, set_and_seq, uimodel_set_and_seq)
FYAI_TEST_ENTRY(uimodel, consumers, uimodel_consumers)
FYAI_TEST_ENTRY(uimodel, builders_bounded, uimodel_builders_bounded)
FYAI_TEST_ENTRY(uimodel, log_entry, uimodel_log_entry)
FYAI_TEST_ENTRY(uimodel, log_bounded, uimodel_log_bounded)
FYAI_TEST_ENTRY(uimodel, bands, uimodel_bands)
FYAI_TEST_ENTRY(uimodel, view_detached, uimodel_view_detached)
FYAI_TEST_ENTRY(uimodel, transcript_live, uimodel_transcript_live)
FYAI_TEST_ENTRY(uimodel, draw_live, uimodel_draw_live)
FYAI_TEST_ENTRY(uimodel, session_head, uimodel_session_head)
FYAI_TEST_ENTRY(uimodel, views_render, uimodel_views_render)

struct seen {
	int calls;
	unsigned long long seq;
	char model[32];
};

static void uimodel_seen(void *data, enum fyai_ui_store store,
			 unsigned long long seq, fy_generic root)
{
	struct seen *seen = data;

	(void)store;
	seen->calls++;
	seen->seq = seq;
	snprintf(seen->model, sizeof(seen->model), "%s",
		 fy_get(root, "model", ""));
}

/* Write a session root with one member "model". */
static int uimodel_put(struct fyai_ctx *ctx, const char *model)
{
	struct fy_generic_builder *gb = fyai_uimodel_begin(ctx);
	int rc;

	rc = gb ? fyai_uimodel_set(ctx, FYAI_UI_SESSION,
				   fy_mapping(gb, "model", model)) : -1;
	fyai_uimodel_end(ctx);
	return rc;
}

int uimodel_set_and_seq(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	fy_generic root;
	unsigned long long seq;
	int rc;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	root = fyai_uimodel_get(&ctx, FYAI_UI_SESSION);
	seq = fyai_uimodel_seq(&ctx, FYAI_UI_SESSION);
	FYAI_TCHECK(fy_is_invalid(root) && seq == 0);
	rc = uimodel_put(&ctx, "alpha");
	seq = fyai_uimodel_seq(&ctx, FYAI_UI_SESSION);
	FYAI_TCHECK(rc == 1 && seq == 1);
	/* The store keeps a copy: a reset of the scratch builder keeps it. */
	(void)fyai_uimodel_begin(&ctx);
	fyai_uimodel_end(&ctx);
	root = fyai_uimodel_get(&ctx, FYAI_UI_SESSION);
	FYAI_TCHECK(!strcmp(fy_get(root, "model", ""), "alpha"));
	/* An equal root changes nothing. */
	rc = uimodel_put(&ctx, "alpha");
	seq = fyai_uimodel_seq(&ctx, FYAI_UI_SESSION);
	FYAI_TCHECK(rc == 0 && seq == 1);
	rc = uimodel_put(&ctx, "beta");
	seq = fyai_uimodel_seq(&ctx, FYAI_UI_SESSION);
	FYAI_TCHECK(rc == 1 && seq == 2);
	fyai_uimodel_release(&ctx);
	FYAI_TCHECK(!ctx.uistores->uimodel);
	printf("ok - a store copies its root and counts each change\n");
	return 0;
}

int uimodel_consumers(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	struct seen seen = { 0 };
	int rc;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	rc = fyai_uimodel_subscribe(&ctx, uimodel_seen, &seen);
	FYAI_TCHECK(!rc);
	rc = uimodel_put(&ctx, "gamma");
	FYAI_TCHECK(rc == 1 && seen.calls == 1 && seen.seq == 1);
	FYAI_TCHECK(!strcmp(seen.model, "gamma"));
	/* A forked child drops the model and the consumers of the parent. */
	fyai_uimodel_abandon(&ctx);
	FYAI_TCHECK(!ctx.uistores->uimodel);
	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	rc = uimodel_put(&ctx, "delta");
	FYAI_TCHECK(rc == 1 && seen.calls == 1);
	fyai_uimodel_release(&ctx);
	printf("ok - a consumer sees each change until it is dropped\n");
	return 0;
}

/*
 * Writes reuse the same builders, the scratch builder and the two of the
 * store, so the model does not grow with the number of writes.
 */
int uimodel_builders_bounded(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	struct fy_generic_builder *first, *gb;
	fy_generic prev, root, value;
	int i, rc;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	first = fyai_uimodel_begin(&ctx);
	fyai_uimodel_end(&ctx);
	FYAI_TCHECK(first);
	prev = fy_invalid;
	for (i = 0; i < 10000; i++) {
		gb = fyai_uimodel_begin(&ctx);
		FYAI_TCHECK(gb == first);
		value = fy_mapping(gb, "count", (long long)i, "text",
				   fy_sprintfa("value %d of a string that does "
					       "not fit in a word", i));
		rc = fyai_uimodel_set(&ctx, FYAI_UI_SESSION, value);
		fyai_uimodel_end(&ctx);
		root = fyai_uimodel_get(&ctx, FYAI_UI_SESSION);
		FYAI_TCHECK(rc == 1 && fy_get(root, "count", -1LL) == i);
		/* The root before stays valid until the next write. */
		FYAI_TCHECK(!i || fy_get(prev, "count", -1LL) == i - 1);
		prev = root;
	}
	fyai_uimodel_release(&ctx);
	printf("ok - writes reuse the builders of the model\n");
	return 0;
}

/* The newest entry of the log store, or fy_invalid. */
static fy_generic uimodel_log_last(struct fyai_ctx *ctx)
{
	fy_generic entries = fy_get(fyai_uimodel_get(ctx, FYAI_UI_LOG),
				    "entries", fy_seq_empty);

	return fy_empty(entries) ? fy_invalid :
		fy_get_at(entries, fy_len(entries) - 1);
}

int uimodel_log_entry(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	fy_generic entry, parts, part;
	unsigned long long seq;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	/* Output outside a span is not recorded. */
	fyai_uilog_sink(&ctx, FYAI_SINK_NOTICE, false, "stray\n", 6);
	FYAI_TCHECK(!ctx.uistores->uilog);
	fyai_uilog_begin(&ctx);
	fyai_uilog_sink(&ctx, FYAI_SINK_NOTICE, true, "**done**", 8);
	fyai_uilog_sink(&ctx, FYAI_SINK_STATUS, false, "status\n", 7);
	fyai_uilog_end(&ctx, "status", false, true, true);
	entry = uimodel_log_last(&ctx);
	parts = fy_get(entry, "parts", fy_seq_empty);
	FYAI_TCHECK(!strcmp(fy_get(entry, "title", ""), "status"));
	FYAI_TCHECK(fy_get(entry, "level", -1LL) == FYAIET_INFO);
	FYAI_TCHECK(fy_len(parts) == 2);
	part = fy_get_at(parts, 0);
	FYAI_TCHECK(!strcmp(fy_get(part, "stream", ""), "notice"));
	FYAI_TCHECK(!strcmp(fy_get(part, "md", ""), "**done**"));
	part = fy_get_at(parts, 1);
	FYAI_TCHECK(!strcmp(fy_get(part, "stream", ""), "status"));
	FYAI_TCHECK(!strcmp(fy_get(part, "text", ""), "status\n"));
	/* A span that gave nothing adds no entry. */
	seq = fyai_uimodel_seq(&ctx, FYAI_UI_LOG);
	fyai_uilog_begin(&ctx);
	fyai_uilog_end(&ctx, "quiet", false, true, true);
	FYAI_TCHECK(fyai_uimodel_seq(&ctx, FYAI_UI_LOG) == seq);
	/* An error span is an error entry. */
	fyai_uilog_begin(&ctx);
	fyai_uilog_sink(&ctx, FYAI_SINK_NOTICE, false, "failed\n", 7);
	fyai_uilog_end(&ctx, "fail", true, true, true);
	entry = uimodel_log_last(&ctx);
	FYAI_TCHECK(fy_get(entry, "level", -1LL) == FYAIET_ERROR);
	FYAI_TCHECK(fy_get(entry, "error", false));
	fyai_uilog_release(&ctx);
	fyai_uimodel_release(&ctx);
	printf("ok - a span records its output as one entry of the log\n");
	return 0;
}

int uimodel_log_bounded(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	fy_generic entries;
	int i;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	for (i = 0; i < FYAI_UILOG_MAX + 25; i++) {
		fyai_uilog_begin(&ctx);
		fyai_uilog_sink(&ctx, FYAI_SINK_NOTICE, false, "x\n", 2);
		fyai_uilog_end(&ctx, "n", false, true, true);
	}
	entries = fy_get(fyai_uimodel_get(&ctx, FYAI_UI_LOG), "entries",
			 fy_seq_empty);
	FYAI_TCHECK(fy_len(entries) == FYAI_UILOG_MAX);
	FYAI_TCHECK(fy_get(fy_get_at(entries, 0), "id", 0LL) == 26);
	fyai_uilog_release(&ctx);
	fyai_uimodel_release(&ctx);
	printf("ok - the log store keeps the newest entries\n");
	return 0;
}

/* The band of the work store at @index, or fy_invalid. */
static fy_generic uimodel_band(struct fyai_ctx *ctx, size_t index)
{
	fy_generic bands = fy_get(fyai_uimodel_get(ctx, FYAI_UI_WORK), "bands",
				  fy_seq_empty);

	return index < fy_len(bands) ? fy_get_at(bands, index) : fy_invalid;
}

/* The state of the last band that a write of the work store ended. */
static void uimodel_band_state(void *data, enum fyai_ui_store store,
			       unsigned long long seq, fy_generic root)
{
	char *state = data;
	fy_generic band;

	(void)seq;
	if (store != FYAI_UI_WORK)
		return;
	fy_foreach(band, fy_get(root, "bands", fy_seq_empty))
		if (fy_is_valid(fy_get(band, "state", fy_invalid)))
			snprintf(state, 32, "%s %s", fy_get(band, "state", ""),
				 fy_get(band, "cause", "-"));
}

int uimodel_bands(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	/* The registry knows a band, and a source its owner, by address only. */
	char one = 0, two = 0, owner_a = 0, owner_b = 0, state[32] = "";
	int rc;
	struct fyai_sink_band *a = (struct fyai_sink_band *)&one;
	struct fyai_sink_band *b = (struct fyai_sink_band *)&two;
	fy_generic band;
	const char *text;
	size_t len;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	fyai_uiwork_band_open(&ctx, a, true, "**shell**", "ls");
	fyai_uiwork_band_paint(&ctx, a, NULL, NULL, "rows\n", 5);
	band = uimodel_band(&ctx, 0);
	FYAI_TCHECK(!strcmp(fy_get(band, "format", ""), "rows"));
	FYAI_TCHECK(!strcmp(fy_get(band, "text", ""), "rows\n"));
	FYAI_TCHECK(!strcmp(fy_get(band, "command", ""), "ls"));
	/* The source of a stream replaces what was painted. */
	fyai_uiwork_band_source(&ctx, a, &owner_a, "terminal", NULL, 8, true, "ab", 2);
	fyai_uiwork_band_source(&ctx, a, &owner_a, "terminal", NULL, 8, true,
				"\rc", 2);
	band = uimodel_band(&ctx, 0);
	FYAI_TCHECK(!strcmp(fy_get(band, "format", ""), "terminal"));
	FYAI_TCHECK(fy_is_invalid(fy_get(band, "text", fy_invalid)));
	FYAI_TCHECK(fy_get(band, "length", 0LL) == 4);
	text = fyai_uimodel_text(&ctx, fy_get(band, "source", 0LL), &len);
	FYAI_TCHECK(len == 4 && !memcmp(text, "ab\rc", 4));
	/* A painted body does not replace the source. */
	fyai_uiwork_band_paint(&ctx, a, NULL, NULL, "rendered\n", 9);
	FYAI_TCHECK(fy_is_invalid(fy_get(uimodel_band(&ctx, 0), "text",
					 fy_invalid)));
	/* Another stream starts the source again. */
	fyai_uiwork_band_source(&ctx, a, &owner_b, "code", "c", 8, true,
				"int", 3);
	band = uimodel_band(&ctx, 0);
	FYAI_TCHECK(fy_get(band, "length", 0LL) == 3);
	FYAI_TCHECK(!strcmp(fy_get(band, "language", ""), "c"));
	/* A second shared band replaces the first; a tile band stands. */
	fyai_uiwork_band_open(&ctx, b, false, "tile", NULL);
	fyai_uiwork_band_open(&ctx, a, true, "again", NULL);
	FYAI_TCHECK(!strcmp(fy_get(uimodel_band(&ctx, 0), "title", ""),
			    "tile"));
	FYAI_TCHECK(!strcmp(fy_get(uimodel_band(&ctx, 1), "title", ""),
			    "again"));
	FYAI_TCHECK(fy_is_invalid(uimodel_band(&ctx, 2)));
	/* A consumer sees how a band ended, then the band goes. */
	rc = fyai_uimodel_subscribe(&ctx, uimodel_band_state, state);
	FYAI_TCHECK(!rc);
	fyai_uiwork_band_end(&ctx, NULL, FYAI_UIWORK_CLOSED, false, "failed",
			     NULL);
	FYAI_TCHECK(!strcmp(state, "closed failed"));
	fyai_uiwork_band_end(&ctx, b, FYAI_UIWORK_COMMITTED, true, NULL,
			     NULL);
	FYAI_TCHECK(!strcmp(state, "committed -"));
	FYAI_TCHECK(fy_is_invalid(uimodel_band(&ctx, 0)));
	fyai_uiwork_release(&ctx);
	fyai_uimodel_release(&ctx);
	printf("ok - the work store holds each band from its input\n");
	return 0;
}

int uimodel_view_detached(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_branch_state bstate = {};
	struct fyai_turnstate turn = {};
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .bstate = &bstate, .turn = &turn, .out = &fout, .uistores = &uistores, .screen = &screen };
	struct fyai_ctx view;
	struct fyai_view_own own;
	char one;
	int rc;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	rc = uimodel_put(&ctx, "live");
	FYAI_TCHECK(rc == 1 && ctx.uistores->uimodel);
	view = ctx;
	fyai_uimodel_view_detach(&view, &own);
	rc = uimodel_put(&view, "view");
	fyai_uiwork_band_open(&view, (struct fyai_sink_band *)&one, true,
			      "view", NULL);
	fyai_uilog_begin(&view);
	FYAI_TCHECK(rc < 0 && !view.uistores->uimodel && !view.uistores->uiwork && !view.uistores->uilog);
	FYAI_TCHECK(!strcmp(fy_get(fyai_uimodel_get(&ctx, FYAI_UI_SESSION),
				   "model", ""), "live"));
	fyai_uimodel_release(&ctx);
	printf("ok - an offscreen view writes no model\n");
	return 0;
}

int uimodel_transcript_live(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	fy_generic root, live, recorded;
	const char *text;
	size_t len;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	fyai_uitranscript_begin(&ctx, "assistant");
	fyai_uitranscript_append(&ctx, "Hello ", 6, true);
	fyai_uitranscript_append(&ctx, "[tool", 5, false);
	fyai_uitranscript_append(&ctx, " call]", 6, false);
	fyai_uitranscript_append(&ctx, " done", 5, true);
	fyai_uitranscript_append(&ctx, "[x]", 3, false);
	fyai_uitranscript_fragment(&ctx, fy_mapping("kind", "tool_head",
						    "start", 6LL, "end", 17LL));
	live = fy_get(fyai_uimodel_get(&ctx, FYAI_UI_TRANSCRIPT), "live",
		      fy_invalid);
	FYAI_TCHECK(!strcmp(fy_get(live, "tag", ""), "assistant"));
	FYAI_TCHECK(fy_get(live, "length", 0LL) == 25);
	text = fyai_uimodel_text(&ctx, fy_get(live, "source", 0LL), &len);
	FYAI_TCHECK(len == 25 && !memcmp(text, "Hello [tool call] done[x]", 25));
	/* Recorded appends that follow each other make one range. */
	recorded = fy_get(live, "recorded", fy_seq_empty);
	FYAI_TCHECK(fy_len(recorded) == 2);
	FYAI_TCHECK(fy_equal(fy_get_at(recorded, 0), fy_sequence(6LL, 17LL)));
	FYAI_TCHECK(fy_equal(fy_get_at(recorded, 1), fy_sequence(22LL, 25LL)));
	FYAI_TCHECK(!strcmp(fy_get(fy_get_at(fy_get(live, "fragments",
		fy_seq_empty), 0), "kind", ""), "tool_head"));
	fyai_uitranscript_end(&ctx, "finalized");
	root = fyai_uimodel_get(&ctx, FYAI_UI_TRANSCRIPT);
	FYAI_TCHECK(fy_is_null(fy_get(root, "live", fy_invalid)));
	FYAI_TCHECK(!strcmp(fy_get(fy_get(root, "last", fy_invalid), "state",
				   ""), "finalized"));
	fyai_uitranscript_release(&ctx);
	fyai_uimodel_release(&ctx);
	printf("ok - the transcript store holds the live document\n");
	return 0;
}

int uimodel_draw_live(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	const char *out;
	size_t len;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	ctx.out->sink = fyai_sink_create_capture(&ctx);
	FYAI_TCHECK(ctx.out->sink);
	/* The renderer gives the sink the source that no band presented. */
	fyai_uitranscript_begin(&ctx, "assistant");
	fyai_uitranscript_append(&ctx, "Hello ", 6, true);
	fyai_uitranscript_pause(&ctx, true);
	fyai_uitranscript_append(&ctx, "[tool]", 6, false);
	fyai_uitranscript_pause(&ctx, false);
	fyai_uitranscript_append(&ctx, "done", 4, true);
	fyai_uitranscript_end(&ctx, "finalized");
	out = fyai_sink_captured(ctx.out->sink, &len);
	FYAI_TCHECK(len == 10 && !memcmp(out, "Hello done", 10));
	/* A discarded document gives the sink nothing. */
	fyai_uitranscript_begin(&ctx, "assistant");
	fyai_uitranscript_append(&ctx, "lost", 4, true);
	fyai_uitranscript_end(&ctx, "discarded");
	out = fyai_sink_captured(ctx.out->sink, &len);
	FYAI_TCHECK(len == 10);
	fyai_uitranscript_release(&ctx);
	fyai_uimodel_release(&ctx);
	fyai_sink_destroy(ctx.out->sink);
	printf("ok - the renderer draws the live document from the store\n");
	return 0;
}

int uimodel_session_head(void)
{
	struct fyai_cfg cfg = { 0 };
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .out = &fout, .uistores = &uistores, .screen = &screen };
	fy_generic head;

	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	fyai_session_head_set(&ctx, fy_mapping("updated", 1700000000000001LL,
					       "op", "turn"));
	head = fy_get(fyai_uimodel_get(&ctx, FYAI_UI_SESSION), "head",
		      fy_invalid);
	FYAI_TCHECK(fy_get(head, "updated", 0LL) == 1700000000000001LL);
	FYAI_TCHECK(!strcmp(fy_get(head, "op", ""), "turn"));
	/* No entry is null. */
	fyai_session_head_set(&ctx, fy_invalid);
	FYAI_TCHECK(fy_is_null(fy_get(fyai_uimodel_get(&ctx, FYAI_UI_SESSION),
				      "head", fy_invalid)));
	fyai_uimodel_release(&ctx);
	printf("ok - the session store holds the head of the branch\n");
	return 0;
}

/* Give each view what the producer wrote, as a stream of frames does. */
struct views {
	struct fyai_uiview *v[3];
};

static void views_frame(void *data, fy_generic frame)
{
	struct views *views = data;
	int i;

	for (i = 0; i < 3; i++)
		(void)fyai_uiview_apply(views->v[i], frame);
}

/* The widest row of @s in columns, with no escape sequences. */
static size_t views_widest(const char *s)
{
	size_t cols = 0, widest = 0;

	for (; *s; s++) {
		if (*s == '\033') {
			while (s[1] && !(s[1] >= '@' && s[1] <= '~' &&
					 s[1] != '['))
				s++;
			if (s[1])
				s++;
		} else if (*s == '\n') {
			cols = 0;
		} else if (((unsigned char)*s & 0xc0) != 0x80) {
			cols++;
			if (cols > widest)
				widest = cols;
		}
	}
	return widest;
}

int uimodel_views_render(void)
{
	static const char task[] = "Count the words of the report.";
	static const char reply[] = "The report has a paragraph that is long "
		"enough to wrap in a narrow view and not in a wide one.\n";
	struct fyai_cfg cfg = { 0 };
	struct fyai_transient transient = {};
	struct fyai_ctx ctx = { .cfg = &cfg, .transient = &transient };
	struct fyai_buf rows[3] = {};
	struct fyai_cfg light_cfg;
	struct fyai_ctx light;
	struct views views = {}, later = {};
	struct fyai_uistream stream = {
		.source = &ctx,
		.emit = views_frame,
		.data = &views,
	};
	struct fy_generic_builder *gb;
	int i;

	cfg.markdown = true;
	cfg.markdown_mode = "stream";
	cfg.color = "on";
	cfg.tool_preview_lines = 4;
	fyai_test_attach(&ctx);
	ctx.tty->stdout_tty = true;
	ctx.turn->last_message = fy_invalid;
	ctx.tools = fy_invalid;
	ctx.toolspec->spec = fy_invalid;
	ctx.bstate->config = fy_invalid;
	ctx.bstate->catalog = fy_invalid;
	ctx.bstate->branches = fy_invalid;
	ctx.bstate->prev = fy_invalid;
	ctx.bstate->desc = fy_invalid;
	ctx.bstate->agent = fy_invalid;
	ctx.turn->last_token_extents = fy_invalid;
	FYAI_TCHECK(!fyai_uimodel_create(&ctx));
	/* A dark and a wide view, a light and a wide one, a narrow one. */
	cfg.theme_variant = "dark";
	views.v[0] = fyai_uiview_create(&ctx, 72);
	/* A view follows the settings of its base, so the light ones have a
	 * base of their own, as another client has. */
	light_cfg = cfg;
	light_cfg.theme_variant = "light";
	light = ctx;
	light.cfg = &light_cfg;
	views.v[1] = fyai_uiview_create(&light, 72);
	views.v[2] = fyai_uiview_create(&light, 36);
	FYAI_TCHECK(views.v[0] && views.v[1] && views.v[2]);
	FYAI_TCHECK(!fyai_uistream_start(&stream));

	/* The task card, a reply that streams, and a call that runs. */
	fyai_uitranscript_task(&ctx, task);
	fyai_uitranscript_begin(&ctx, "user");
	fyai_uitranscript_append(&ctx, task, strlen(task), true);
	fyai_uitranscript_end(&ctx, "finalized");
	fyai_uitranscript_begin(&ctx, "assistant");
	fyai_uitranscript_append(&ctx, reply, strlen(reply), true);
	gb = fyai_uimodel_begin(&ctx);
	FYAI_TCHECK(gb);
	FYAI_TCHECK(fyai_uimodel_set(&ctx, FYAI_UI_WORK,
		fy_mapping(gb, "bands", fy_sequence(
			fy_mapping("id", 1LL, "title", "**Read** report.md",
				   "format", "rows",
				   "text", "first line of it\n")))) > 0);
	fyai_uimodel_end(&ctx);

	for (i = 0; i < 3; i++) {
		FYAI_TCHECK(!fyai_uiview_rows(views.v[i], &rows[i]));
		printf("--- view %d\n%s\n", i, rows[i].data);
		FYAI_TCHECK(strstr(rows[i].data, "Count the words"));
		FYAI_TCHECK(strstr(rows[i].data, "report.md"));
		FYAI_TCHECK(strstr(rows[i].data, "first line of it"));
		FYAI_TCHECK(strstr(rows[i].data, "paragraph"));
	}
	FYAI_TCHECK(views_widest(rows[0].data) <= 72);
	FYAI_TCHECK(views_widest(rows[1].data) <= 72);
	FYAI_TCHECK(views_widest(rows[2].data) <= 36);
	/* The theme of a view gives its colours, not that of the producer. */
	FYAI_TCHECK(strcmp(rows[0].data, rows[1].data));

	fyai_uitranscript_end(&ctx, "finalized");
	for (i = 0; i < 3; i++) {
		rows[i].len = 0;
		FYAI_TCHECK(!fyai_uiview_rows(views.v[i], &rows[i]));
		FYAI_TCHECK(strstr(rows[i].data, "Count the words"));
		FYAI_TCHECK(strstr(rows[i].data, "paragraph"));
		/* The task and its document are one card. */
		FYAI_TCHECK(!strstr(strstr(rows[i].data, "Count the") + 1,
				    "Count the"));
		free(rows[i].data);
	}
	/* A view that comes later gets what the journal of another kept, and
	 * a new width renders that again. */
	later.v[0] = later.v[1] = later.v[2] = fyai_uiview_create(&ctx, 72);
	FYAI_TCHECK(later.v[0]);
	fyai_uiview_replay(views.v[0], views_frame, &later);
	rows[0] = (struct fyai_buf){};
	FYAI_TCHECK(!fyai_uiview_rows(later.v[0], &rows[0]));
	FYAI_TCHECK(strstr(rows[0].data, "Count the words"));
	FYAI_TCHECK(strstr(rows[0].data, "paragraph"));
	FYAI_TCHECK(fyai_uiview_sync(later.v[0], 36) == 1);
	FYAI_TCHECK(!fyai_uiview_sync(later.v[0], 36));
	rows[0].len = 0;
	FYAI_TCHECK(!fyai_uiview_rows(later.v[0], &rows[0]));
	FYAI_TCHECK(strstr(rows[0].data, "Count the words"));
	FYAI_TCHECK(views_widest(rows[0].data) <= 36);
	cfg.theme_variant = "light";
	FYAI_TCHECK(fyai_uiview_sync(later.v[0], 36) == 1);
	rows[0].len = 0;
	FYAI_TCHECK(!fyai_uiview_rows(later.v[0], &rows[0]));
	FYAI_TCHECK(!strstr(rows[0].data, "48;2;40;42;46m"));
	free(rows[0].data);
	fyai_uiview_destroy(later.v[0]);
	fyai_uistream_stop(&stream);
	for (i = 0; i < 3; i++)
		fyai_uiview_destroy(views.v[i]);
	fyai_uitranscript_release(&ctx);
	fyai_uimodel_release(&ctx);
	printf("ok - views render the model of another context\n");
	return 0;
}
