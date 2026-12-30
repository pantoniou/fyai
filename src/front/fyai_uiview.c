/*
 * fyai_uiview.c - render the UI model of another process
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_markdown.h"
#include "fyai_terminal_view.h"
#include "fyai_tools.h"
#include "fyai_tools_int.h"
#include "fyai_sink.h"
#include "fyai_uimodel.h"
#include "fyai_uistream.h"
#include "fyai_uiview.h"

/*
 * The context that renders. It is a copy of the base context. It owns what the
 * renderer writes: the settings, the sink, the stores with their model, the
 * screen with no terminal, the turn and the branch state, and a builder.
 */
struct uiview_shell {
	struct uiview_shell *next;
	long long source;		/* the text of its terminal */
	size_t shown;
	struct fyai_terminal_view *view;
	struct fyai_sink_band *band;
};

struct uiview_render {
	struct uiview_shell *shells;
	struct fyai_ctx context;
	struct fyai_cfg cfg;
	struct fyai_out out;
	struct fyai_uistores uistores;
	struct fyai_screen screen;
	struct fyai_branch_state bstate;
	struct fyai_turnstate turn;
	struct fyai_transient transient;
};

/* One frame of the journal, or a run of them folded into one. */
struct uiview_entry {
	struct uiview_entry *prev, *next;
	struct fy_generic_builder *gb;
	fy_generic frame;		/* a store frame, or invalid */
	/* A text: its id, the offset of the first byte, and the bytes. */
	long long id;
	size_t offset;
	struct fyai_buf data;
	bool closed;
};

struct fyai_uiview {
	struct fyai_ctx *base;
	struct uiview_render *render;
	int width;
	/* What the rows were rendered with. */
	const char *variant;
	const void *palette;
	struct uiview_entry *head, *tail;
};

/*
 * Take the settings of the base again: a change of them frees old values. A
 * view draws each frame as it comes: a repaint that waits for a throttle
 * would come after its rows were taken.
 */
static void uiview_settings(struct fyai_uiview *v, struct uiview_render *r)
{
	r->cfg = *v->base->cfg;
	r->cfg.render_width = v->width;
	r->cfg.tool_update_interval_ms = 0;
	r->cfg.markdown_update_interval_ms = 0;
}

static void uiview_refresh(struct fyai_uiview *v)
{
	uiview_settings(v, v->render);
}

static void uiview_shell_free(struct uiview_shell *sh)
{
	fyai_terminal_view_destroy(sh->view);
	free(sh);
}

/*
 * A shell of the sub-agent is not a band of its work store: it is an item with
 * the bytes of its terminal. Replay them, and keep the screen in a band of the
 * sink. The band goes into the rows when the program ends.
 */
static int uiview_shells(struct uiview_render *r)
{
	struct fyai_ctx *ctx = &r->context;
	fy_generic items, item, term;
	struct uiview_shell **shp, *sh;
	struct fyai_buf screen = {0};
	const char *text, *title;
	long long source;
	size_t len, trimmed;
	bool saved, live;
	int rc = 0;

	items = fy_get(fyai_uimodel_get(ctx, FYAI_UI_WORK), "items",
		       fy_seq_empty);
	/* The bands of the sink are those that this renderer draws. */
	saved = r->out.sink->drawing;
	r->out.sink->drawing = true;
	shp = &r->shells;
	while ((sh = *shp)) {
		live = false;
		fy_foreach(item, items) {
			term = fy_get(item, "terminal", fy_invalid);
			live = live ||
			       (fy_get(term, "source", 0LL) == sh->source &&
				!fy_get(item, "exited", false));
		}
		if (live) {
			shp = &sh->next;
			continue;
		}
		*shp = sh->next;
		fyai_sink_band_commit(sh->band);
		uiview_shell_free(sh);
	}
	fy_foreach(item, items) {
		term = fy_get(item, "terminal", fy_invalid);
		source = fy_get(term, "source", 0LL);
		if (!source || fy_get(item, "exited", false) ||
		    fy_equal(fy_get(item, "kind", fy_invalid), "agent"))
			continue;
		for (sh = r->shells; sh && sh->source != source; sh = sh->next)
			;
		title = fy_get(item, "title", "");
		if (!sh) {
			sh = calloc(1, sizeof(*sh));
			fyai_error_check(ctx, sh, err,
					 "cannot keep a shell of an agent");
			sh->source = source;
			sh->view = fyai_terminal_view_create(ctx,
					fy_get(term, "rows", 24),
					fy_get(term, "cols", 80), 0);
			sh->band = sh->view ?
				fyai_sink_band_open(r->out.sink, false,
						    title, NULL) : NULL;
			if (!sh->band) {
				uiview_shell_free(sh);
				goto err;
			}
			sh->next = r->shells;
			r->shells = sh;
		}
		text = fyai_uimodel_text(ctx, source, &len);
		if (len <= sh->shown)
			continue;
		(void)fyai_terminal_view_feed(sh->view, text + sh->shown,
					      len - sh->shown);
		sh->shown = len;
		screen.len = 0;
		rc = fyai_terminal_view_rows_sgr(sh->view,
				markdown_tool_output_indent(ctx->cfg), false,
				&screen);
		fyai_error_check(ctx, !rc, err,
				 "cannot draw a shell of an agent");
		trimmed = fyai_inline_screen_trim(ctx, screen.data,
						  screen.len);
		fyai_sink_band_paint(sh->band, title, NULL, screen.data,
				     trimmed, NULL);
	}
out:
	r->out.sink->drawing = saved;
	free(screen.data);
	return rc;
err:
	rc = -1;
	goto out;
}

static void uiview_render_destroy(struct uiview_render *r)
{
	struct uiview_shell *sh;

	if (!r)
		return;
	/* The sink frees its bands. */
	while ((sh = r->shells)) {
		r->shells = sh->next;
		uiview_shell_free(sh);
	}
	/* The sink releases the bands of the renderer before it goes. */
	if (r->out.sink)
		fyai_sink_destroy(r->out.sink);
	r->out.sink = NULL;
	fyai_uimodel_release(&r->context);
	fy_generic_builder_destroy(r->transient.gb);
	free(r);
}

static struct uiview_render *uiview_render_create(struct fyai_uiview *v)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_ctx *base = v->base;
	struct uiview_render *r;

	r = calloc(1, sizeof(*r));
	fyai_error_check(base, r, err, "cannot make a view of a UI model");
	r->context = *base;
	uiview_settings(v, r);
	r->context.cfg = &r->cfg;
	r->out = *base->out;
	r->out.sink = NULL;
	r->out.display_output = NULL;
	r->context.out = &r->out;
	fyai_uistores_init(&r->uistores, base->uistores->loop,
			   base->uistores->diag);
	r->context.uistores = &r->uistores;
	r->screen = *base->screen;
	r->screen.ui = NULL;
	r->screen.gfx_ui = NULL;
	r->screen.images = NULL;
	r->screen.browser = NULL;
	r->context.screen = &r->screen;
	r->bstate = *base->bstate;
	r->context.bstate = &r->bstate;
	r->turn = *base->turn;
	r->context.turn = &r->turn;
	fyai_transient_init(&r->transient);
	r->transient.gb = fy_generic_builder_create(&gbcfg);
	r->context.transient = &r->transient;
	fyai_error_check(base, r->transient.gb, err,
			 "cannot make a view of a UI model");
	r->out.sink = fyai_sink_create_rows(&r->context);
	if (!r->out.sink || fyai_uimodel_create(&r->context) ||
	    fyai_uimodel_mirror(&r->context, NULL, NULL))
		goto err;
	if (!v->width)
		fyai_uistores_set_draw_off(&r->context, true);
	v->variant = base->cfg->theme_variant;
	v->palette = base->cfg->palette;
	return r;
err:
	uiview_render_destroy(r);
	return NULL;
}

struct fyai_uiview *fyai_uiview_create(struct fyai_ctx *base, int width)
{
	struct fyai_uiview *v;

	v = calloc(1, sizeof(*v));
	fyai_error_check(base, v, err, "cannot make a view of a UI model");
	v->base = base;
	v->width = width;
	v->render = uiview_render_create(v);
	if (!v->render)
		goto err;
	return v;
err:
	free(v);
	return NULL;
}

static void uiview_entry_unlink(struct fyai_uiview *v, struct uiview_entry *e)
{
	if (e->prev)
		e->prev->next = e->next;
	else
		v->head = e->next;
	if (e->next)
		e->next->prev = e->prev;
	else
		v->tail = e->prev;
	e->prev = e->next = NULL;
}

static void uiview_entry_link(struct fyai_uiview *v, struct uiview_entry *e)
{
	e->prev = v->tail;
	if (v->tail)
		v->tail->next = e;
	else
		v->head = e;
	v->tail = e;
}

static void uiview_entry_free(struct uiview_entry *e)
{
	fy_generic_builder_destroy(e->gb);
	free(e->data.data);
	free(e);
}

void fyai_uiview_destroy(struct fyai_uiview *v)
{
	struct uiview_entry *e;

	if (!v)
		return;
	while ((e = v->head)) {
		uiview_entry_unlink(v, e);
		uiview_entry_free(e);
	}
	uiview_render_destroy(v->render);
	free(v);
}

/*
 * Whether @next can take the place of @last: two roots of one store that differ
 * only in how far the work went. A change of the live document, of its pause or
 * of the set of bands and their ends is a step that the renderer must see.
 */
static bool uiview_folds(fy_generic last, fy_generic next)
{
	fy_generic a, b, la, lb, x, y;
	const char *store = fy_get(next, "store", "");
	size_t i, n;

	if (strcmp(fy_get(last, "store", ""), store))
		return false;
	a = fy_get(last, "root", fy_invalid);
	b = fy_get(next, "root", fy_invalid);
	if (!strcmp(store, "transcript")) {
		la = fy_get(a, "live", fy_invalid);
		lb = fy_get(b, "live", fy_invalid);
		return fy_get(la, "source", 0LL) == fy_get(lb, "source", 0LL) &&
		       fy_get(la, "paused", false) ==
		       fy_get(lb, "paused", false) &&
		       fy_equal(fy_get(a, "last", fy_null),
				fy_get(b, "last", fy_null));
	}
	if (!strcmp(store, "work")) {
		x = fy_get(a, "bands", fy_seq_empty);
		y = fy_get(b, "bands", fy_seq_empty);
		n = fy_len(x);
		if (n != fy_len(y))
			return false;
		for (i = 0; i < n; i++) {
			la = fy_get(x, i);
			lb = fy_get(y, i);
			if (fy_get(la, "id", 0LL) != fy_get(lb, "id", 0LL) ||
			    fy_not_equal(fy_get(la, "state", fy_null),
					 fy_get(lb, "state", fy_null)))
				return false;
		}
		/* A shell that starts or ends is a step too. */
		x = fy_get(a, "items", fy_seq_empty);
		y = fy_get(b, "items", fy_seq_empty);
		n = fy_len(x);
		if (n != fy_len(y))
			return false;
		for (i = 0; i < n; i++) {
			la = fy_get(x, i);
			lb = fy_get(y, i);
			if (fy_not_equal(fy_get(la, "terminal", fy_null),
					 fy_get(lb, "terminal", fy_null)) ||
			    fy_get(la, "exited", false) !=
			    fy_get(lb, "exited", false))
				return false;
		}
		return true;
	}
	/* Each entry of the log is shown once, from whichever root holds it. */
	return true;
}

/*
 * The entry that the frame folds into: the latest of its store or text, with no
 * step of a store after it.
 */
static struct uiview_entry *uiview_fold_find(struct fyai_uiview *v,
					     fy_generic frame, long long id)
{
	struct uiview_entry *e;

	for (e = v->tail; e; e = e->prev) {
		if (fy_is_invalid(e->frame)) {
			if (id && e->id == id && !e->closed)
				return e;
			continue;
		}
		if (!id && !strcmp(fy_get(e->frame, "store", ""),
				   fy_get(frame, "store", "")))
			return uiview_folds(e->frame, frame) ? e : NULL;
		/* A pause, the start or the end of a document and a change of
		 * the bands order what is around them. */
		if (e->closed)
			return NULL;
	}
	return NULL;
}

/* Add @frame to the journal. */
static int uiview_keep(struct fyai_uiview *v, fy_generic frame)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	struct uiview_entry *e, *old;
	const char *data;
	long long id;

	id = fy_equal(fy_get(frame, "subtype", fy_invalid), "text") ?
		fy_get(frame, "id", 0LL) : 0;
	old = uiview_fold_find(v, frame, id);
	if (id) {
		data = fy_get(frame, "data", "");
		e = old;
		if (e) {
			uiview_entry_unlink(v, e);
		} else {
			e = calloc(1, sizeof(*e));
			fyai_error_check(v->base, e, err,
					 "cannot keep a frame of a UI model");
			e->frame = fy_invalid;
			e->id = id;
			e->offset = fy_get(frame, "offset", (size_t)0);
		}
		uiview_entry_link(v, e);
		e->closed = fy_get(frame, "closed", false);
		fyai_error_check(v->base,
				 !*data || !fyai_buf_append(&e->data, data),
				 err, "cannot keep the text of a UI model");
		return 0;
	}
	e = calloc(1, sizeof(*e));
	fyai_error_check(v->base, e, err, "cannot keep a frame of a UI model");
	e->gb = fy_generic_builder_create(&gbcfg);
	if (e->gb)
		e->frame = fy_gb_internalize(e->gb, frame);
	if (!e->gb || fy_is_invalid(e->frame)) {
		uiview_entry_free(e);
		fyai_error(v->base, "cannot keep a frame of a UI model");
		return -1;
	}
	if (old) {
		uiview_entry_unlink(v, old);
		uiview_entry_free(old);
	}
	/* A step of a store: nothing before it folds with what follows. */
	e->closed = !old;
	uiview_entry_link(v, e);
	return 0;
err:
	return -1;
}

int fyai_uiview_apply(struct fyai_uiview *v, fy_generic frame)
{
	if (uiview_keep(v, frame))
		return -1;
	uiview_refresh(v);
	if (fyai_uistream_apply(&v->render->context, frame))
		return -1;
	return v->width ? uiview_shells(v->render) : 0;
}

void fyai_uiview_replay(struct fyai_uiview *v, fyai_uistream_emit_fn emit,
			void *data)
{
	struct uiview_entry *e;
	const char *bytes;

	for (e = v->head; e; e = e->next) {
		if (fy_is_valid(e->frame)) {
			emit(data, e->frame);
			continue;
		}
		bytes = e->data.data ? e->data.data : "";
		if (*bytes)
			emit(data, fy_mapping("type", "fyai", "subtype", "text",
				"id", e->id, "offset", (long long)e->offset,
				"data", bytes));
		if (e->closed)
			emit(data, fy_mapping("type", "fyai", "subtype", "text",
				"id", e->id, "closed", true));
	}
}

static void uiview_replayed(void *data, fy_generic frame)
{
	struct fyai_uiview *v = data;

	if (fyai_uistream_apply(&v->render->context, frame) ||
	    (v->width && uiview_shells(v->render)))
		fyai_warning(v->base, "cannot render a view of a UI model again");
}

int fyai_uiview_sync(struct fyai_uiview *v, int width)
{
	struct uiview_render *r, *old = v->render;
	int old_width = v->width;

	if (width == v->width && v->variant == v->base->cfg->theme_variant &&
	    v->palette == v->base->cfg->palette)
		return 0;
	v->width = width;
	r = uiview_render_create(v);
	if (!r) {
		v->width = old_width;
		return -1;
	}
	v->render = r;
	uiview_render_destroy(old);
	fyai_uiview_replay(v, uiview_replayed, v);
	return 1;
}

int fyai_uiview_rows(struct fyai_uiview *v, struct fyai_buf *out)
{
	uiview_refresh(v);
	return fyai_sink_rows(v->render->out.sink, out);
}
