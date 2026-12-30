/*
 * fyai_sink_rows.c - a sink that keeps its presentation as SGR rows
 *
 * A client renders the UI model of a sub-agent with this backend and puts the
 * rows in a tile. The rows are made at cfg->render_width with the theme of the
 * context. They do not reflow: a new width or theme needs a new sink that is
 * given the model again.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_markdown.h"
#include "fyai_sink.h"
#include "fyai_sink_priv.h"
#include "fyai_terminal.h"
#include "fyai_ui.h"

struct sink_rows {
	/* The rows that do not change, and under them the rows of the live
	 * document that its renderer can still replace. */
	struct fyai_buf done;
	struct fyai_buf tail;
	struct markdown_renderer renderer;
	bool live;		/* the renderer draws the open document */
	bool passthrough;	/* the open document is written as it comes */
	bool open;		/* an assistant document is open */
	/* The bands that are open, oldest first. */
	struct fyai_sink_band *bands;
	struct fyai_sink_band *shared;
};

/* The offset of the last @rows rows of @len bytes at @data. */
static size_t rows_last(const char *data, size_t len, size_t rows)
{
	size_t i = len;

	if (!rows)
		return len;
	/* A newline that ends the text ends its last row. */
	if (i && data[i - 1] == '\n')
		i--;
	while (i) {
		if (data[i - 1] == '\n' && !--rows)
			break;
		i--;
	}
	return i;
}

/* Append @len bytes and close the last row. */
static int rows_append(struct fyai_buf *out, const char *data, size_t len)
{
	if (!len)
		return 0;
	if (fyai_buf_append_data(out, data, len))
		return -1;
	return data[len - 1] == '\n' ? 0 : fyai_buf_append(out, "\n");
}

static int rows_render(struct fyai_sink *s, const char *md,
		       struct fyai_buf *out)
{
	struct fyai_ctx *ctx = fyai_sink_ctx(s);
	char *text = NULL;
	size_t len = 0;
	FILE *fp;
	int rc;

	fp = open_memstream(&text, &len);
	fyai_error_check(ctx, fp, err, "cannot open the render of a document");
	if (fyai_fprint_markdown(fp, md, ctx->cfg, 0))
		fputs(md, fp);
	rc = fclose(fp);
	fyai_error_check(ctx, !rc, err, "cannot render a document");
	rc = rows_append(out, text, len);
	free(text);
	return rc;
err:
	free(text);
	return -1;
}

/* Replace the mutable rows and keep the rows that the renderer froze. */
static int rows_apply(struct sink_rows *t, const struct markdown_update *u)
{
	size_t total, cut;

	if (u->backtrack)
		t->tail.len = rows_last(t->tail.data, t->tail.len,
					u->backtrack);
	if (u->content_len &&
	    fyai_buf_append_data(&t->tail, u->content, u->content_len))
		return -1;
	if (!u->freeze)
		return 0;
	total = fyai_count_newlines(t->tail.data, t->tail.len);
	cut = u->freeze >= total ? t->tail.len :
		rows_last(t->tail.data, t->tail.len, total - u->freeze);
	if (cut && fyai_buf_append_data(&t->done, t->tail.data, cut))
		return -1;
	memmove(t->tail.data, t->tail.data + cut, t->tail.len - cut);
	t->tail.len -= cut;
	return 0;
}

static int rows_renderer_start(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;
	struct fyai_ctx *ctx = fyai_sink_ctx(s);
	int rc;

	rc = markdown_renderer_start(ctx->cfg, &t->renderer,
				     markdown_color_enabled(ctx->cfg->color),
				     ctx->cfg->theme_variant);
	fyai_error_check(ctx, !rc, err, "cannot start the display renderer");
	t->live = true;
	return 0;
err:
	return -1;
}

/* Replace the live rows with the healed final render. */
static int rows_renderer_finish(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;
	struct fyai_buf rendered = {0};
	int rc;

	if (!t->live)
		return 0;
	rc = markdown_renderer_finish(&t->renderer, &rendered);
	if (!rc)
		rc = rows_append(&t->done, rendered.data,
				 terminal_trim_blank_rows(rendered.data,
							  rendered.len));
	free(rendered.data);
	markdown_renderer_destroy(&t->renderer);
	t->tail.len = 0;
	t->live = false;
	return rc;
}

static int rows_doc_begin(struct fyai_sink *s, const struct fyai_sink_doc *doc)
{
	struct sink_rows *t = s->state;
	struct fyai_ctx *ctx = fyai_sink_ctx(s);

	/* The renderer of the model draws a card when its document ends. */
	t->open = doc->kind == FYAI_SINK_DOC_ASSISTANT;
	if (!t->open)
		return 0;
	t->passthrough = !ctx->cfg->markdown || !markdown_available(ctx->cfg);
	return t->passthrough ? 0 : rows_renderer_start(s);
}

static int rows_doc_append(struct fyai_sink *s, const char *text, size_t len)
{
	struct sink_rows *t = s->state;
	struct markdown_update update;
	int rc;

	if (!t->open || !len)
		return 0;
	if (t->passthrough)
		return fyai_buf_append_data(&t->done, text, len);
	if (!t->live)
		return 0;
	rc = markdown_renderer_push(&t->renderer, text, len, &update);
	return rc ? -1 : rows_apply(t, &update);
}

static int rows_doc_end(struct fyai_sink *s, bool aborted)
{
	struct sink_rows *t = s->state;

	(void)aborted;
	if (!t->open)
		return 0;
	t->open = false;
	if (t->passthrough)
		return rows_append(&t->done, "\n", 1);
	return rows_renderer_finish(s);
}

static void rows_doc_discard(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;

	if (t->live) {
		/* What was drawn stays, as on a terminal. */
		if (rows_append(&t->done, t->tail.data, t->tail.len))
			fyai_warning(fyai_sink_ctx(s),
				     "cannot keep a discarded document");
		markdown_renderer_destroy(&t->renderer);
	}
	t->tail.len = 0;
	t->live = false;
	t->open = false;
}

static int rows_doc_pause(struct fyai_sink *s)
{
	return rows_renderer_finish(s);
}

static int rows_doc_resume(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;

	if (!t->open || t->passthrough || t->live)
		return 0;
	return rows_renderer_start(s);
}

static bool rows_doc_is_live(const struct fyai_sink *s)
{
	const struct sink_rows *t = s->state;

	return t->live;
}

static bool rows_bands_available(const struct fyai_sink *s)
{
	(void)s;
	return true;
}

static void rows_band_free(struct fyai_sink_band *b)
{
	free(b->title);
	free(b->command);
	free(b->margin);
	free(b->body.data);
	free(b);
}

static void rows_band_unlink(struct sink_rows *t, struct fyai_sink_band *b)
{
	struct fyai_sink_band **pp;

	for (pp = &t->bands; *pp; pp = &(*pp)->inline_next)
		if (*pp == b) {
			*pp = b->inline_next;
			break;
		}
	if (t->shared == b)
		t->shared = NULL;
}

static int rows_band_keep(struct fyai_ctx *ctx, char **dst, const char *src)
{
	char *copy = NULL;

	if (src) {
		copy = strdup(src);
		fyai_error_check(ctx, copy, err, "cannot keep a work band");
	}
	free(*dst);
	*dst = copy;
	return 0;
err:
	return -1;
}

/* The mark at the margin of a band head. */
static char *rows_mark(struct fyai_ctx *ctx, enum fyai_ui_mark mark)
{
	char margin[FYAI_GLYPH_MAX] = "";
	const char *glyph;

	glyph = mark == FYAI_UI_MARK_RUNNING ?
			markdown_glyph(ctx->cfg, "tool.pending", "●") :
		mark == FYAI_UI_MARK_OK ?
			markdown_glyph(ctx->cfg, "tool.ok", "●") :
			markdown_glyph(ctx->cfg, "tool.fail", "×");
	markdown_gutter_mark("", glyph, "", markdown_gutter_cols(ctx->cfg),
			     margin, sizeof(margin));
	return strdup(margin);
}

/*
 * The rows of @b into @out: its head, and its body. A band that runs shows the
 * last rows of its body only.
 */
static int rows_band_render(struct fyai_sink_band *b, enum fyai_ui_mark mark,
			    struct fyai_buf *out)
{
	struct fyai_ctx *ctx = fyai_sink_band_ctx(b);
	const char *title, *body;
	struct fyai_buf top = {0};
	char *margin;
	size_t len, from = 0;
	int rc = -1, max;

	title = b->title ? b->title : b->command ? "shell" : "tool";
	body = b->body.data ? b->body.data : "";
	len = b->body.len;
	while (len && (*body == '\n' || *body == '\r')) {
		body++;
		len--;
	}
	margin = b->margin ? strdup(b->margin) : rows_mark(ctx, mark);
	if (!margin)
		goto out;
	if (markdown_render_margins(ctx->cfg, title, strlen(title), &top,
				    margin, markdown_gutter_blank(ctx->cfg)))
		goto out;
	fyai_buf_trim(&top);
	if (b->command &&
	    fyai_ui_append_shell_command(ctx->cfg, &top, b->command))
		goto out;
	max = ctx->cfg->tool_preview_lines > 0 ?
		ctx->cfg->tool_preview_lines : 1;
	if (mark == FYAI_UI_MARK_RUNNING)
		from = rows_last(body, len, (size_t)max);
	if (rows_append(out, top.data, top.len) ||
	    rows_append(out, body + from, len - from))
		goto out;
	rc = 0;
out:
	free(margin);
	free(top.data);
	return rc;
}

/* Move @b into the rows that do not change. */
static void rows_band_keep_rows(struct fyai_sink *s, struct fyai_sink_band *b,
				enum fyai_ui_mark mark)
{
	struct sink_rows *t = s->state;

	if (rows_band_render(b, mark, &t->done))
		fyai_warning(fyai_sink_ctx(s), "cannot keep the output of a call");
}

static struct fyai_sink_band *rows_band_open(struct fyai_sink *s, bool shared,
					     const char *title,
					     const char *command)
{
	struct sink_rows *t = s->state;
	struct fyai_ctx *ctx = fyai_sink_ctx(s);
	struct fyai_sink_band *b, **pp;

	/* One shared band at a time: the previous one is replaced. */
	if (shared && t->shared) {
		b = t->shared;
		rows_band_unlink(t, b);
		rows_band_free(b);
	}
	b = calloc(1, sizeof(*b));
	fyai_error_check(ctx, b, err, "cannot keep a work band");
	b->ctx = ctx;
	b->kind = SINK_BAND_ROWS;
	if (rows_band_keep(ctx, &b->title, title) ||
	    rows_band_keep(ctx, &b->command, command)) {
		rows_band_free(b);
		goto err;
	}
	for (pp = &t->bands; *pp; pp = &(*pp)->inline_next)
		;
	*pp = b;
	if (shared)
		t->shared = b;
	return b;
err:
	return NULL;
}

static void rows_band_paint(struct fyai_sink_band *b, const char *title,
			    const char *command, const char *body, size_t len,
			    const char *margin)
{
	/* A NULL title keeps the title. */
	if (title && rows_band_keep(fyai_sink_band_ctx(b), &b->title, title))
		return;
	if (command && rows_band_keep(fyai_sink_band_ctx(b), &b->command, command))
		return;
	if (rows_band_keep(fyai_sink_band_ctx(b), &b->margin, margin))
		return;
	b->body.len = 0;
	if (len && fyai_buf_append_data(&b->body, body, len))
		fyai_warning(fyai_sink_band_ctx(b), "cannot keep the body of a work band");
}

static void rows_band_close(struct fyai_sink *s, bool ok, const char *cause,
			    const struct fyai_tool_meter *meter)
{
	struct sink_rows *t = s->state;
	struct fyai_sink_band *b = t->shared;

	(void)meter;
	if (!b)
		return;
	free(b->margin);
	b->margin = NULL;
	rows_band_keep_rows(s, b, ok ? FYAI_UI_MARK_OK : FYAI_UI_MARK_FAILED);
	if (!ok && cause && *cause &&
	    rows_append(&t->done, cause, strlen(cause)))
		fyai_warning(fyai_sink_ctx(s), "cannot keep why a call failed");
	rows_band_unlink(t, b);
	rows_band_free(b);
}

static void rows_band_commit(struct fyai_sink_band *b)
{
	struct fyai_sink *s = fyai_sink_band_ctx(b)->out->sink;

	rows_band_keep_rows(s, b, FYAI_UI_MARK_OK);
	rows_band_unlink(s->state, b);
	rows_band_free(b);
}

static void rows_band_destroy(struct fyai_sink_band *b)
{
	rows_band_unlink(fyai_sink_band_ctx(b)->out->sink->state, b);
	rows_band_free(b);
}

static struct fyai_sink_band *rows_band_shared(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;

	return t->shared;
}

static int rows_markdown(struct fyai_sink *s, enum fyai_sink_stream stream,
			 const char *md)
{
	struct sink_rows *t = s->state;

	if ((stream != FYAI_SINK_TRANSCRIPT && stream != FYAI_SINK_NOTICE) ||
	    !md || !*md)
		return 0;
	return rows_render(s, md, &t->done);
}

static int rows_write(struct fyai_sink *s, enum fyai_sink_stream stream,
		      const char *buf, size_t len)
{
	struct sink_rows *t = s->state;

	if ((stream != FYAI_SINK_TRANSCRIPT && stream != FYAI_SINK_NOTICE) ||
	    !buf || !len)
		return 0;
	return fyai_buf_append_data(&t->done, buf, len);
}

static void rows_destroy(struct fyai_sink *s)
{
	struct sink_rows *t = s->state;
	struct fyai_sink_band *b;

	while ((b = t->bands)) {
		t->bands = b->inline_next;
		rows_band_free(b);
	}
	markdown_renderer_destroy(&t->renderer);
	free(t->done.data);
	free(t->tail.data);
	free(t);
	s->state = NULL;
}

static const struct fyai_sink_ops sink_rows_ops = {
	.name		= "rows",
	.doc_begin	= rows_doc_begin,
	.doc_append	= rows_doc_append,
	.doc_end	= rows_doc_end,
	.doc_discard	= rows_doc_discard,
	.doc_pause	= rows_doc_pause,
	.doc_resume	= rows_doc_resume,
	.doc_is_live	= rows_doc_is_live,
	.bands_available = rows_bands_available,
	.band_open	= rows_band_open,
	.band_paint	= rows_band_paint,
	.band_close	= rows_band_close,
	.band_commit	= rows_band_commit,
	.band_destroy	= rows_band_destroy,
	.band_shared	= rows_band_shared,
	.markdown	= rows_markdown,
	.write		= rows_write,
	.destroy	= rows_destroy,
};

struct fyai_sink *fyai_sink_create_rows(struct fyai_ctx *ctx)
{
	struct fyai_sink *s;
	struct sink_rows *t;

	s = calloc(1, sizeof(*s));
	t = calloc(1, sizeof(*t));
	fyai_error_check(ctx, s && t, err, "cannot make a sink of rows");
	s->ctx = ctx;
	s->ops = &sink_rows_ops;
	s->state = t;
	fyai_flow_reset(&s->flow, ctx->cfg);
	return s;
err:
	free(s);
	free(t);
	return NULL;
}

int fyai_sink_rows(struct fyai_sink *s, struct fyai_buf *out)
{
	struct sink_rows *t;
	struct fyai_sink_band *b;

	if (!s || s->ops != &sink_rows_ops)
		return -1;
	t = s->state;
	if (fyai_buf_append_data(out, t->done.data ? t->done.data : "",
				 t->done.len) ||
	    fyai_buf_append_data(out, t->tail.data ? t->tail.data : "",
				 t->tail.len))
		return -1;
	for (b = t->bands; b; b = b->inline_next)
		if (rows_band_render(b, FYAI_UI_MARK_RUNNING, out))
			return -1;
	return 0;
}
