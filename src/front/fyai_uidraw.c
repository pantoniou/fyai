/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_display.h"
#include "fyai_flow.h"
#include "fyai_markdown.h"
#include "fyai_sink.h"
#include "fyai_tool_meter.h"
#include "fyai_ui.h"
#include "fyai_uidraw.h"
#include "fyai_uiwork.h"
#include "utils.h"

/*
 * A band of the work store, drawn by a band of the display. A band with
 * source feeds a stream that renders it at the width of the band.
 */
struct uidraw_band {
	struct uidraw_band *next;
	long long id;
	struct fyai_sink_band *band;
	bool shared;
	struct fyai_fenced_stream stream;
	long long source;
	size_t shown;
	char *title, *command, *language;
	char *viewed;			/* the tool view last rendered */
	char *rows;			/* the rows last painted, no stream */
	size_t frame;			/* the activity mark of those rows */
	unsigned int interval_ms;	/* 0 until the mark is known */
	int64_t next_ms;		/* when the mark advances */
};

struct fyai_uidraw {
	/* The live document: its text, the bytes the sink has, its tag, and
	 * whether its render stopped at a checkpoint. */
	long long live_source;
	size_t live_shown;
	size_t frag_next;		/* the next fragment to look at */
	/* The call of the last title row was not presented while it ran:
	 * this display draws its title and its bodies. */
	bool call_unshown;
	char live_tag[16];
	bool live_paused;
	/* The newest entry of the log shown. A mirror does not show the
	 * entries of its snapshot: they were shown before it attached. */
	long long log_shown;
	bool attached;
	struct uidraw_band *bands;
	/* The lines that this mirror echoed, oldest first, whose cards the
	 * owner of the model records later. */
	char **echoed;
	size_t nechoed;
	/* The text of a card that a mirror draws when its document ends: the
	 * text of the model closes with the document. */
	struct fyai_buf card;
	size_t img_next;	/* the next fragment to look at for an image */
	bool task_drawn;	/* the card of the task of a sub-agent */
};

/* Give the images of the fragments that came to the display. */
static void uidraw_images_take(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			       fy_generic live)
{
	fy_generic frags = fy_get(live, "fragments", fy_seq_empty), frag;
	size_t n = fy_len(frags);

	for (; d->img_next < n; d->img_next++) {
		frag = fy_get(frags, d->img_next);
		if (fy_not_equal(fy_get(frag, "kind", ""), "image"))
			continue;
		if (fyai_display_image_keep(ctx, fy_get(frag, "digest", ""),
					    fy_get(frag, "media_type", ""),
					    fy_get(frag, "width", 0LL),
					    fy_get(frag, "height", 0LL),
					    fy_get(frag, "data", fy_invalid),
					    fy_get(frag, "target", "")))
			fyai_warning(ctx, "cannot keep an image of a card");
	}
}

static struct fyai_uidraw *uidraw(struct fyai_ctx *ctx)
{
	if (fyai_uistores_detached(ctx))
		return NULL;
	if (!ctx->uistores->uidraw) {
		ctx->uistores->uidraw = calloc(1, sizeof(*ctx->uistores->uidraw));
		fyai_error_check(ctx, ctx->uistores->uidraw, err,
				 "cannot keep the renderer of the UI model");
	}
	return ctx->uistores->uidraw;
err:
	return NULL;
}

/* A failure to draw is a display failure: the turn continues. */
#define uidraw_warn_check(_ctx, _cond, _what)				\
	do {								\
		if (!(_cond))						\
			fyai_warning((_ctx), "cannot draw %s", (_what));\
	} while (0)

static enum fyai_sink_doc_kind uidraw_doc_kind(const char *tag)
{
	if (!strcmp(tag, "system"))
		return FYAI_SINK_DOC_SYSTEM;
	if (!strcmp(tag, "user") || !strcmp(tag, "agent"))
		return FYAI_SINK_DOC_USER;
	return FYAI_SINK_DOC_ASSISTANT;
}

/*
 * A tool result that the worker recorded without presenting it was shown by a
 * band while the call ran. A local session prints the result when the band
 * is gone, so this display does the same with the fragments that came. A
 * call that no band or surface showed (`shown` is not set on its title)
 * draws in a local session whole when it ends: this display draws its title
 * and its bodies too.
 */
static void uidraw_results(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			   fy_generic live, size_t len, const char *text)
{
	fy_generic frags = fy_get(live, "fragments", fy_seq_empty), frag, range;
	size_t n = fy_len(frags), start, end, rs, re;
	struct fyai_tool_meter meter;
	const char *kind;
	bool covered, diff;
	int rc;

	for (; d->frag_next < n; d->frag_next++) {
		frag = fy_get(frags, d->frag_next);
		start = fy_get(frag, "start", (size_t)0);
		end = fy_get(frag, "end", (size_t)0);
		if (end > len)
			return;
		kind = fy_get(frag, "kind", "");
		diff = !strcmp(kind, "tool_text") &&
		       fy_equal(fy_get(frag, "tool", ""), "diff");
		if (!diff && strcmp(kind, "tool_result") &&
		    strcmp(kind, "tool_head") && strcmp(kind, "tool_body"))
			continue;
		covered = false;
		fy_foreach(range, fy_get(live, "recorded", fy_seq_empty)) {
			rs = fy_number(fy_get_at(range, 0), (size_t)0);
			re = fy_number(fy_get_at(range, 1), (size_t)0);
			covered = covered || (rs <= start && end <= re);
		}
		if (!strcmp(kind, "tool_head"))
			d->call_unshown = covered &&
					  !fy_get(frag, "shown", false);
		if (!covered)
			continue;
		if (!strcmp(kind, "tool_head")) {
			if (!d->call_unshown)
				continue;
			fyai_tool_meter_parse(fy_get(frag, "meter"), &meter);
			rc = fyai_display_recorded_head(ctx, text + start,
				end - start, fy_get(frag, "ok", true),
				fy_get(frag, "cause", ""), &meter);
			uidraw_warn_check(ctx, !rc, "a tool title");
			continue;
		}
		if (!strcmp(kind, "tool_body")) {
			if (!d->call_unshown)
				continue;
			rc = fyai_display_recorded_body(ctx, text + start,
				end - start, fy_get(frag, "lang", ""),
				fy_get(frag, "tool", ""));
			uidraw_warn_check(ctx, !rc, "a tool body");
			continue;
		}
		if (diff)
			rc = fyai_display_recorded_diff(ctx, text + start,
							end - start);
		else
			rc = fyai_display_recorded_result(ctx, text + start,
				end - start, fy_get(frag, "lang", ""),
				fy_get(frag, "tool", ""));
		uidraw_warn_check(ctx, !rc, diff ? "a tool diff" :
				  "a tool result");
	}
}

/*
 * Give the sink the bytes of the live document up to @length, the length
 * that the store names, less the recorded ranges: a band presented them.
 */
static void uidraw_live_feed(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			     fy_generic live)
{
	fy_generic range, recorded;
	const char *text;
	size_t len, start, end, from;
	int rc = 0;

	text = fyai_uimodel_text(ctx, d->live_source, &len);
	end = fy_get(live, "length", (size_t)0);
	if (end < len)
		len = end;
	if (fyai_uimodel_mirrored(ctx))
		uidraw_images_take(ctx, d, live);
	/* A fragment can come after its text. */
	if (len <= d->live_shown) {
		if (fyai_uimodel_mirrored(ctx))
			uidraw_results(ctx, d, live, len, text);
		return;
	}
	if (fyai_uimodel_mirrored(ctx) && strcmp(d->live_tag, "assistant") &&
	    fyai_buf_append_data(&d->card, text + d->live_shown,
					len - d->live_shown))
		fyai_warning(ctx, "cannot keep the text of a card");
	from = d->live_shown;
	recorded = fy_get(live, "recorded", fy_seq_empty);
	fy_foreach(range, recorded) {
		start = fy_number(fy_get_at(range, 0), (size_t)0);
		end = fy_number(fy_get_at(range, 1), (size_t)0);
		if (end <= from || start >= len)
			continue;
		if (start > from && !rc) {
			rc = fyai_sink_doc_append(ctx->out->sink, text + from,
						  start - from);
		}
		from = end < len ? end : len;
	}
	if (from < len && !rc) {
		rc = fyai_sink_doc_append(ctx->out->sink, text + from, len - from);
	}
	d->live_shown = len;
	uidraw_warn_check(ctx, !rc, "the live document");
	if (fyai_uimodel_mirrored(ctx))
		uidraw_results(ctx, d, live, len, text);
}

/*
 * Whether the card @text of @len bytes is the card of an echoed line. The
 * stored card is the line, and after a blank row the attachment rows that the
 * echo did not know. Take that line and the older ones, which no card follows.
 */
static bool uidraw_echo_take(struct fyai_uidraw *d, const char *text,
			     size_t len)
{
	size_t i, n, k;

	for (i = 0; i < d->nechoed; i++) {
		n = strlen(d->echoed[i]);
		if (n > len || memcmp(d->echoed[i], text, n) ||
		    (n < len && strncmp(text + n, "\n\n", len - n < 2 ?
					len - n : 2)))
			continue;
		for (k = 0; k <= i; k++)
			free(d->echoed[k]);
		memmove(d->echoed, d->echoed + i + 1,
			(d->nechoed - i - 1) * sizeof(*d->echoed));
		d->nechoed -= i + 1;
		return true;
	}
	return false;
}

/* The live document ended as @state says: finalized, aborted or discarded. */
static void uidraw_live_end(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			    const char *state)
{
	const char *text;
	size_t len;
	int rc = 0;

	if (!strcmp(state, "discarded"))
		fyai_sink_doc_discard(ctx->out->sink);
	else
		rc = fyai_sink_doc_end(ctx->out->sink, !strcmp(state, "aborted"));
	uidraw_warn_check(ctx, !rc, "the end of the live document");
	/* A mirror draws a card whole when its document ends: the line was
	 * typed in the process that owns the model. */
	if (fyai_uimodel_mirrored(ctx) && strcmp(d->live_tag, "assistant") &&
	    strcmp(state, "discarded")) {
		text = d->card.data ? d->card.data : "";
		len = d->card.len;
		if (!strcmp(d->live_tag, "user") &&
		    uidraw_echo_take(d, text, len)) {
			/* The echo is drawn already. */
		} else {
			(void)fyai_render_display_output(ctx, d->live_tag,
							 text);
		}
	}
	d->img_next = 0;
	/*
	 * The turns stored so far lack the display output of this document: a
	 * view that drew them now would show the call without its diff for a
	 * moment. The rows stay until the turns that hold it arrive.
	 */
	if (fyai_uimodel_mirrored(ctx) && !strcmp(state, "finalized"))
		fyai_uistores_set_stored_awaited(ctx, true);
	d->card.len = 0;
	d->live_source = 0;
	d->live_shown = 0;
	d->frag_next = 0;
	d->call_unshown = false;
	d->live_paused = false;
}

/* Follow the members "live" and "last" of the transcript store. */
static void uidraw_transcript(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			      fy_generic root)
{
	fy_generic live = fy_get(root, "live", fy_invalid);
	fy_generic last = fy_get(root, "last", fy_invalid);
	fy_generic task = fy_get(root, "task", fy_invalid);
	long long source = fy_get(live, "source", 0LL);
	bool paused = fy_get(live, "paused", false);
	const char *str;
	int rc;

	/*
	 * The card of the task of a sub-agent comes first. Its document, when
	 * this mirror also gets it, is then not drawn again.
	 */
	str = fy_castp(&task, "");
	if (*str && !d->task_drawn && fyai_uimodel_mirrored(ctx)) {
		d->task_drawn = true;
		(void)fyai_render_display_output(ctx, "user", str);
		if (fyai_uidraw_echoed(ctx, str))
			fyai_warning(ctx, "cannot keep the task of a sub-agent");
	}
	if (d->live_source && d->live_source != source)
		uidraw_live_end(ctx, d, fy_get(last, "state", "discarded"));
	if (!source)
		return;
	if (!d->live_source) {
		d->live_source = source;
		d->live_shown = 0;
		d->frag_next = 0;
		d->call_unshown = false;
		d->live_paused = false;
		snprintf(d->live_tag, sizeof(d->live_tag), "%s",
			 fy_get(live, "tag", "assistant"));
		rc = fyai_sink_doc_begin(ctx->out->sink,
					 uidraw_doc_kind(d->live_tag));
		uidraw_warn_check(ctx, !rc, "the live document");
	}
	uidraw_live_feed(ctx, d, live);
	if (paused == d->live_paused)
		return;
	d->live_paused = paused;
	rc = paused ? fyai_sink_doc_pause(ctx->out->sink) :
		      fyai_sink_doc_resume(ctx->out->sink);
	uidraw_warn_check(ctx, !rc, "the live document");
}

/*
 * Present a part of an entry of the log as the span gave it to the sink. The
 * span captured every stream as the output of the command, so each part is a
 * notice here.
 */
static int uidraw_log_part(struct fyai_ctx *ctx, fy_generic part)
{
	enum fyai_sink_stream stream = FYAI_SINK_NOTICE;
	fy_generic text;
	const char *str;
	char *item = NULL;
	size_t len = 0;
	FILE *fp = NULL;
	int rc;

	if (fy_equal(fy_get(part, "stream", ""), "drain")) {
		fp = open_memstream(&item, &len);
		fyai_error_check(ctx, fp, err, "cannot format a diagnostic");
		/* The pane shows a diagnostic with no module prefix. */
		fyai_diag_format_item(fp, fy_get(part, "item", fy_invalid),
				      fyai_diag_source(fyai_ctx_diag(ctx)), false);
		rc = fclose(fp);
		rc = rc ? -1 : fyai_sink_write(ctx->out->sink, FYAI_SINK_NOTICE,
					       item, len);
		free(item);
		return rc;
	}
	text = fy_get(part, "md", fy_invalid);
	if (fy_is_invalid(text)) {
		text = fy_get(part, "text", fy_invalid);
		str = fy_castp(&text, "");
		return fyai_sink_write(ctx->out->sink, stream, str, strlen(str));
	}
	str = fy_castp(&text, "");
	if (fy_get(part, "source", false))
		return fyai_sink_markdown_source(ctx->out->sink, stream, str);
	return fyai_sink_markdown(ctx->out->sink, stream, str);
err:
	return -1;
}

/* Show each new entry of the log store with the display of @ctx. */
static void uidraw_log(struct fyai_ctx *ctx, struct fyai_uidraw *d,
		       fy_generic root)
{
	fy_generic entry, part, entries, parts;
	bool skip = !d->attached && fyai_uimodel_mirrored(ctx);
	char *rows;
	size_t len;
	long long id;
	int rc;

	entries = fy_get(root, "entries", fy_seq_empty);
	fy_foreach(entry, entries) {
		id = fy_get(entry, "id", 0LL);
		if (id <= d->log_shown)
			continue;
		d->log_shown = id;
		if (skip)
			continue;
		rc = 0;
		/* A view has no results popup: the parts are its rows. */
		if (!fyai_ui_active(ctx)) {
			if (!fyai_uimodel_mirrored(ctx))
				continue;
			parts = fy_get(entry, "parts", fy_seq_empty);
			fy_foreach(part, parts)
				rc = rc ? rc : uidraw_log_part(ctx, part);
			uidraw_warn_check(ctx, !rc, "the output of a command");
			continue;
		}
		fyai_ui_pane_capture(ctx);
		parts = fy_get(entry, "parts", fy_seq_empty);
		fy_foreach(part, parts) {
			rc = uidraw_log_part(ctx, part);
			if (rc)
				break;
		}
		rows = fyai_ui_pane_captured(ctx, &len);
		/* A local session set it for the span; a mirror reads it. */
		if (fyai_uimodel_mirrored(ctx))
			fyai_ui_pane_status(ctx, fy_get(entry, "status", false));
		uidraw_warn_check(ctx, !rc && rows, "the output of a command");
		if (rows)
			fyai_ui_log_show(ctx, fy_get(entry, "title", ""),
				fy_get(entry, "error", false),
				fy_get(entry, "level", FYAIET_INFO),
				fy_get(entry, "show_output", true),
				fy_get(entry, "command", true), rows, len);
		if (fyai_uimodel_mirrored(ctx))
			fyai_ui_pane_status(ctx, false);
		/* The output that the transcript took goes with its command. */
		if (fyai_uimodel_mirrored(ctx) && fyai_uistores_keeps_log(ctx))
			fyai_uistores_log_kept(ctx,
				fy_get(entry, "request", (const char *)NULL),
				fyai_ui_pane_take(ctx));
		free(rows);
	}
}

bool fyai_uidraw_bands(struct fyai_ctx *ctx)
{
	return !fyai_uistores_detached(ctx) && fyai_ui_active(ctx) &&
	       !fyai_uimodel_mirrored(ctx);
}

/* The sink calls of this renderer open the bands of the display. */
static bool uidraw_sink_begin(struct fyai_ctx *ctx)
{
	bool saved;

	if (!ctx->out->sink)
		return false;
	saved = ctx->out->sink->drawing;
	ctx->out->sink->drawing = true;
	return saved;
}

static void uidraw_sink_end(struct fyai_ctx *ctx, bool saved)
{
	if (ctx->out->sink)
		ctx->out->sink->drawing = saved;
}

static void uidraw_band_free(struct uidraw_band *b)
{
	free(b->title);
	free(b->command);
	free(b->language);
	free(b->viewed);
	free(b->rows);
	free(b);
}

/* Push the source of @b up to @length, the length the store names. */
static int uidraw_band_feed(struct fyai_ctx *ctx, struct uidraw_band *b,
			    size_t length)
{
	const char *text;
	size_t len;
	int rc;

	if (!b->source || !b->stream.active)
		return 0;
	text = fyai_uimodel_text(ctx, b->source, &len);
	if (len > length)
		len = length;
	if (len <= b->shown)
		return 0;
	rc = fyai_fenced_stream_push(&b->stream, text + b->shown,
				     len - b->shown);
	b->shown = len;
	return rc;
}

/*
 * Start the stream of @b for the source that @item names: a quoted stream for
 * Markdown, a highlighted one for code, a plain one for the bytes of a
 * program, with the rows and the indent of the stream of the producer.
 */
static int uidraw_band_stream(struct fyai_ctx *ctx, struct uidraw_band *b,
			      fy_generic item)
{
	const char *format, *language;
	size_t lines;
	int rc;

	format = fy_get(item, "format", "");
	language = fy_get(item, "language", (const char *)NULL);
	lines = ctx->cfg->tool_history_lines > 0 ?
		ctx->cfg->tool_history_lines : 0;
	lines = fy_get(item, "lines", lines);
	fyai_fenced_stream_finish(&b->stream);
	memset(&b->stream, 0, sizeof(b->stream));
	free(b->language);
	b->language = language ? strdup(language) : NULL;
	b->source = fy_get(item, "source", 0LL);
	b->shown = 0;
	rc = !strcmp(format, "markdown") ?
		fyai_markdown_quote_stream_start(&b->stream, ctx, ctx->cfg,
			lines, NULL, true) :
		fyai_fenced_stream_start(&b->stream, ctx, ctx->cfg,
			b->language, lines,
			fy_get(item, "indent", true) ?
			markdown_tool_output_indent(ctx->cfg) : NULL,
			NULL, true);
	if (rc)
		return -1;
	b->stream.title = b->title;
	b->stream.command = b->command;
	fyai_fenced_stream_bind_band(&b->stream, b->band);
	return uidraw_band_feed(ctx, b, fy_get(item, "length", (size_t)0));
}

/* Render the view of a tool call that @item holds, as its producer did. */
static int uidraw_band_view(struct fyai_ctx *ctx, struct uidraw_band *b,
			    fy_generic item)
{
	struct fyai_md_block blocks[64];
	struct fyai_md_blocks list = { .item = blocks };
	struct fyai_buf body = {0};
	fy_generic text = fy_get(item, "text", fy_invalid), block, blks;
	const char *str;
	char *title = NULL;
	int rc;

	str = fy_castp(&text, "");

	/* A change of another band repeats this one: render it once. */
	if (b->viewed && !strcmp(b->viewed, str))
		return 0;
	free(b->viewed);
	b->viewed = strdup(str);
	blks = fy_get(item, "blocks", fy_seq_empty);
	fy_foreach(block, blks) {
		if (list.count == ARRAY_SIZE(blocks))
			break;
		blocks[list.count].start = fy_get(block, "start", (size_t)0);
		blocks[list.count].end = fy_get(block, "end", (size_t)0);
		/* Borrowed from the item for the render. */
		blocks[list.count].lang = (char *)fy_get(block, "lang",
							 (const char *)NULL);
		list.count++;
	}
	rc = fyai_tool_view_render(ctx, str, strlen(str), &list,
				   fy_get(item, "preview", (size_t)0),
				   &title, &body);
	if (!rc && body.len)
		fyai_sink_band_paint(b->band, NULL, NULL, body.data, body.len,
				     NULL);
	free(title);
	free(body.data);
	return rc;
}

/* End @b as the band of its producer ended. */
static void uidraw_band_end(struct fyai_ctx *ctx, struct uidraw_band *b,
			    fy_generic item)
{
	const char *state = fy_get(item, "state", "destroyed");
	struct fyai_tool_meter meter;

	fyai_fenced_stream_finish(&b->stream);
	fyai_tool_meter_parse(fy_get(item, "meter"), &meter);
	if (!strcmp(state, "closed"))
		fyai_sink_band_close(ctx->out->sink, fy_get(item, "ok", true),
				     fy_get(item, "cause", (const char *)NULL),
				     &meter);
	else if (!strcmp(state, "committed"))
		fyai_sink_band_commit(b->band);
	else if (!b->shared && !strcmp(state, "discarded"))
		fyai_sink_band_discard(b->band);
	else if (!b->shared)
		fyai_sink_band_destroy(b->band);
}

/* Keep @slot as @text, "" for none; true when it changed. */
static int uidraw_band_name(struct fyai_ctx *ctx, char **slot,
			    const char *text, bool *changed)
{
	char *copy;

	if (!strcmp(*slot ? *slot : "", text))
		return 0;
	copy = *text ? strdup(text) : NULL;
	fyai_error_check(ctx, copy || !*text, err, "cannot keep a band");
	free(*slot);
	*slot = copy;
	*changed = true;
	return 0;
err:
	return -1;
}

/* Take the title and the command of @b from the store. A stream that runs
 * draws its head again. */
static int uidraw_band_names(struct fyai_ctx *ctx, struct uidraw_band *b,
			     const char *title, const char *command)
{
	bool changed = false;

	if (uidraw_band_name(ctx, &b->title, title, &changed) ||
	    uidraw_band_name(ctx, &b->command, command, &changed))
		return -1;
	if (!changed)
		return 0;
	b->stream.title = b->title;
	b->stream.command = b->command;
	if (b->stream.active)
		fyai_fenced_stream_repaint(&b->stream);
	return 0;
}

/* Draw the member "bands" of the work store with bands of the display. */
static int uidraw_bands_draw(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			     fy_generic root)
{
	struct uidraw_band **bp, *b;
	fy_generic bands, item;
	const char *title, *command, *format, *text;
	bool found;
	int rc;

	bands = fy_get(root, "bands", fy_seq_empty);
	/* A band that left without a state is dropped. */
	bp = &d->bands;
	while ((b = *bp)) {
		found = false;
		fy_foreach(item, bands)
			found = found || fy_get(item, "id", 0LL) == b->id;
		if (found) {
			bp = &b->next;
			continue;
		}
		*bp = b->next;
		fyai_fenced_stream_finish(&b->stream);
		if (!b->shared)
			fyai_sink_band_destroy(b->band);
		uidraw_band_free(b);
	}
	fy_foreach(item, bands) {
		for (b = d->bands; b && b->id != fy_get(item, "id", 0LL);
		     b = b->next)
			;
		title = fy_get(item, "title", "");
		command = fy_get(item, "command", "");
		format = fy_get(item, "format", "rows");
		if (!b && fy_is_valid(fy_get(item, "state", fy_invalid)))
			continue;
		if (!b) {
			b = calloc(1, sizeof(*b));
			fyai_error_check(ctx, b, err, "cannot keep a band");
			b->id = fy_get(item, "id", 0LL);
			b->shared = fy_get(item, "shared", false);
			b->title = *title ? strdup(title) : NULL;
			b->command = *command ? strdup(command) : NULL;
			b->band = fyai_sink_band_open(ctx->out->sink, b->shared,
						      b->title, b->command);
			if (!b->band) {
				uidraw_band_free(b);
				continue;
			}
			b->next = d->bands;
			d->bands = b;
		}
		/* A producer names the call after the band opens. */
		if (uidraw_band_names(ctx, b, title, command))
			return -1;
		if (fy_is_valid(fy_get(item, "state", fy_invalid))) {
			for (bp = &d->bands; *bp != b; bp = &(*bp)->next)
				;
			*bp = b->next;
			uidraw_band_end(ctx, b, item);
			uidraw_band_free(b);
			continue;
		}
		if (!strcmp(format, "tool-view")) {
			if (uidraw_band_view(ctx, b, item))
				return -1;
			continue;
		}
		if (strcmp(format, "rows")) {
			rc = b->source != fy_get(item, "source", 0LL) ?
				uidraw_band_stream(ctx, b, item) :
				uidraw_band_feed(ctx, b,
					fy_get(item, "length", (size_t)0));
			if (rc)
				return -1;
			continue;
		}
		/* No title is NULL, as a producer gives it. */
		text = fy_get(item, "text", "");
		fyai_sink_band_paint(b->band, b->title, b->command, text,
				     strlen(text), NULL);
		/* The mark of a band with no stream moves with the clock. */
		if (!b->rows || strcmp(b->rows, text)) {
			free(b->rows);
			b->rows = strdup(text);
			fyai_error_check(ctx, b->rows, err,
					 "cannot keep a band");
		}
	}
	return 0;
err:
	return -1;
}

static void uidraw_work(struct fyai_ctx *ctx, struct fyai_uidraw *d,
			fy_generic root)
{
	bool saved;
	int rc;

	/* A view renders the bands of a mirror with no terminal. */
	if (!fyai_sink_bands_available(ctx->out->sink) ||
	    (!fyai_uidraw_bands(ctx) && !fyai_uimodel_mirrored(ctx)))
		return;
	saved = uidraw_sink_begin(ctx);
	rc = uidraw_bands_draw(ctx, d, root);
	uidraw_sink_end(ctx, saved);
	uidraw_warn_check(ctx, !rc, "the bands of the work pane");
}

int fyai_uidraw_band_cols(struct fyai_ctx *ctx,
			  const struct fyai_sink_band *shadow)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;
	long long id = fyai_uiwork_band_id(ctx, shadow);
	struct uidraw_band *b;

	for (b = d ? d->bands : NULL; b; b = b->next)
		if (b->id == id)
			return fyai_sink_band_cols(b->band);
	return 0;
}

void fyai_uidraw_animate(struct fyai_ctx *ctx, int64_t now)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;
	struct uidraw_band *b;
	char *margin;
	bool saved;

	if (!d || !d->bands)
		return;
	saved = uidraw_sink_begin(ctx);
	for (b = d->bands; b; b = b->next) {
		if (b->stream.active) {
			(void)fyai_fenced_stream_animate(&b->stream, now);
			continue;
		}
		if (b->shared || !b->rows)
			continue;
		if (!b->next_ms) {
			margin = fyai_ui_indicator(ctx, FYAI_UI_MARK_RUNNING, 0,
						   &b->interval_ms);
			free(margin);
			b->next_ms = now + b->interval_ms;
			continue;
		}
		if (!b->interval_ms || now < b->next_ms)
			continue;
		margin = fyai_ui_indicator(ctx, FYAI_UI_MARK_RUNNING,
					   ++b->frame, NULL);
		if (!margin)
			continue;
		fyai_sink_band_paint(b->band, b->title, b->command, b->rows,
				     strlen(b->rows), margin);
		free(margin);
		b->next_ms = now + b->interval_ms;
	}
	uidraw_sink_end(ctx, saved);
}

void fyai_uidraw_bands_release(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;
	struct uidraw_band *b;
	bool saved;

	if (!d || !d->bands)
		return;
	saved = uidraw_sink_begin(ctx);
	while ((b = d->bands)) {
		d->bands = b->next;
		fyai_fenced_stream_finish(&b->stream);
		if (!b->shared)
			fyai_sink_band_destroy(b->band);
		uidraw_band_free(b);
	}
	uidraw_sink_end(ctx, saved);
}

void fyai_uidraw_store(struct fyai_ctx *ctx, enum fyai_ui_store store,
		       fy_generic root)
{
	struct fyai_uidraw *d = uidraw(ctx);

	if (!d || fyai_uistores_draw_off(ctx))
		return;
	switch (store) {
	case FYAI_UI_TRANSCRIPT:
		uidraw_transcript(ctx, d, root);
		break;
	case FYAI_UI_LOG:
		uidraw_log(ctx, d, root);
		break;
	case FYAI_UI_WORK:
		uidraw_work(ctx, d, root);
		break;
	default:
		break;
	}
}

void fyai_uidraw_attached(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = uidraw(ctx);

	if (d)
		d->attached = true;
}

int fyai_uidraw_echoed(struct fyai_ctx *ctx, const char *line)
{
	struct fyai_uidraw *d = uidraw(ctx);
	char **v;

	if (!d)
		return -1;
	v = realloc(d->echoed, (d->nechoed + 1) * sizeof(*v));
	fyai_error_check(ctx, v, err, "cannot keep the line that was echoed");
	d->echoed = v;
	d->echoed[d->nechoed] = strdup(line);
	fyai_error_check(ctx, d->echoed[d->nechoed], err,
			 "cannot keep the line that was echoed");
	d->nechoed++;
	return 0;
err:
	return -1;
}

void fyai_uidraw_restart(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;

	if (d)
		d->log_shown = 0;
	fyai_uistores_set_stored_awaited(ctx, false);
}

void fyai_uidraw_finish(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;

	if (d && d->live_source)
		uidraw_live_end(ctx, d, "aborted");
	fyai_uidraw_bands_release(ctx);
}

void fyai_uidraw_release(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;

	if (!d)
		return;
	fyai_uidraw_bands_release(ctx);
	while (d->nechoed)
		free(d->echoed[--d->nechoed]);
	free(d->echoed);
	free(d->card.data);
	free(d);
	ctx->uistores->uidraw = NULL;
}

void fyai_uidraw_abandon(struct fyai_ctx *ctx)
{
	struct fyai_uidraw *d = ctx ? ctx->uistores->uidraw : NULL;
	struct uidraw_band *b;

	/* The bands are the display of the parent: forget them. */
	while (d && (b = d->bands)) {
		d->bands = b->next;
		uidraw_band_free(b);
	}
	fyai_uidraw_release(ctx);
}
