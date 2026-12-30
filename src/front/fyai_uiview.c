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
#include "fyai_sink.h"
#include "fyai_uimodel.h"
#include "fyai_uiview.h"

/*
 * The context is a copy. It owns what the renderer writes: the settings, the
 * sink, the stores with their model, the screen with no terminal, the turn and
 * the branch state, and a builder.
 */
struct fyai_uiview {
	struct fyai_ctx context;
	struct fyai_cfg cfg;
	struct fyai_out out;
	struct fyai_uistores uistores;
	struct fyai_screen screen;
	struct fyai_branch_state bstate;
	struct fyai_turnstate turn;
	struct fyai_transient transient;
};

struct fyai_uiview *fyai_uiview_create(struct fyai_ctx *base, int width)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_uiview *v;

	v = calloc(1, sizeof(*v));
	fyai_error_check(base, v, err, "cannot make a view of a UI model");
	v->context = *base;
	v->cfg = *base->cfg;
	v->cfg.render_width = width;
	v->context.cfg = &v->cfg;
	v->out = *base->out;
	v->out.sink = NULL;
	v->out.display_output = NULL;
	v->context.out = &v->out;
	fyai_uistores_init(&v->uistores, base->uistores->loop,
			   base->uistores->diag);
	v->context.uistores = &v->uistores;
	v->screen = *base->screen;
	v->screen.ui = NULL;
	v->screen.gfx_ui = NULL;
	v->screen.images = NULL;
	v->screen.browser = NULL;
	v->context.screen = &v->screen;
	v->bstate = *base->bstate;
	v->context.bstate = &v->bstate;
	v->turn = *base->turn;
	v->context.turn = &v->turn;
	fyai_transient_init(&v->transient);
	v->transient.gb = fy_generic_builder_create(&gbcfg);
	v->context.transient = &v->transient;
	fyai_error_check(base, v->transient.gb, err,
			 "cannot make a view of a UI model");
	v->out.sink = fyai_sink_create_rows(&v->context);
	if (!v->out.sink || fyai_uimodel_create(&v->context) ||
	    fyai_uimodel_mirror(&v->context, NULL, NULL))
		goto err;
	return v;
err:
	fyai_uiview_destroy(v);
	return NULL;
}

void fyai_uiview_destroy(struct fyai_uiview *v)
{
	if (!v)
		return;
	/* The sink releases the bands of the renderer before it goes. */
	if (v->out.sink)
		fyai_sink_destroy(v->out.sink);
	v->out.sink = NULL;
	fyai_uimodel_release(&v->context);
	fy_generic_builder_destroy(v->transient.gb);
	free(v);
}

int fyai_uiview_store(struct fyai_uiview *v, const char *name, fy_generic root)
{
	return fyai_uimodel_mirror_store(&v->context, name, root);
}

int fyai_uiview_text(struct fyai_uiview *v, long long id, size_t offset,
		     const char *data, size_t len, bool closed)
{
	return fyai_uimodel_mirror_text(&v->context, id, offset, data, len, closed);
}

int fyai_uiview_rows(struct fyai_uiview *v, struct fyai_buf *out)
{
	return fyai_sink_rows(v->out.sink, out);
}
