/* SPDX-License-Identifier: MIT */
/*
 * A view of the UI model of another process, such as a sub-agent: a context of
 * its own with a mirror of the model, which the renderer of the model draws
 * into rows with the theme and the settings of the context it was made from.
 */
#ifndef FYAI_UIVIEW_H
#define FYAI_UIVIEW_H

#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_buf;
struct fyai_ctx;
struct fyai_uiview;

/*
 * Make a view that renders @width columns, or with 0 a view that only keeps
 * the mirror. @base lends its settings and its
 * palette, and must outlive the view. NULL with a diagnostic.
 */
struct fyai_uiview *fyai_uiview_create(struct fyai_ctx *base, int width);
void fyai_uiview_destroy(struct fyai_uiview *view);

/* Apply a frame of the owner to the mirror, which draws it
 * (src/front/fyai_uistream.h). */
int fyai_uiview_apply(struct fyai_uiview *view, fy_generic frame);

/* The context of the mirror, for a reader of its model. */
struct fyai_ctx *fyai_uiview_context(struct fyai_uiview *view);

/* Append the rows of the view to @out. */
int fyai_uiview_rows(struct fyai_uiview *view, struct fyai_buf *out);

#endif
