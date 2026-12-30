/* SPDX-License-Identifier: MIT */
/* What the backends of the sink share. */
#ifndef FYAI_SINK_PRIV_H
#define FYAI_SINK_PRIV_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai_scratch.h"
#include "fyai_sink.h"
#include "utils.h"

struct fytim_workband;

/* A shared sequential band or an independently owned parallel band. */
/* Where a band is drawn. The terminal backend chooses it when the band opens. */
enum sink_band_kind {
	/* No tile, and nothing is presented. A process with no display has such
	 * bands, which a remote client reads from the work store. */
	SINK_BAND_HEADLESS,
	/* The band of a producer while the renderer draws the work bands. It
	 * keeps its last paint, which is compared with the band that the
	 * renderer drew. */
	SINK_BAND_SHADOW,
	SINK_BAND_SHARED,	/* the shared tool band of the UI */
	SINK_BAND_INLINE,	/* a block of the transcript view */
	SINK_BAND_TILE,		/* independent work-pane tile */
	SINK_BAND_ROWS,		/* a band of a rows sink */
};

/* The kept paint of a tile or a block. */
enum sink_band_paint {
	SINK_PAINT_NONE,	/* nothing is kept */
	SINK_PAINT_HELD,	/* kept, and not presented: the tile has no width */
	SINK_PAINT_SHOWN,	/* kept and presented */
};

struct fyai_sink_band {
	struct fyai_ctx *ctx;
	enum sink_band_kind kind;
	struct fytim_workband *wb;	/* set for a tile only */
	struct fyai_sink_band *inline_next;	/* the next of the sink */

	/*
	 * The last paint of a tile. Rows are wrapped at the granted width. A
	 * paint made before the first grant is held and presented when the
	 * grant arrives or the band commits.
	 */
	char *title;
	char *command;
	char *margin;
	struct fyai_buf body;
	enum sink_band_paint paint;
	bool discard;	/* destroyed with no rows to follow it */

	/* Renders the rows again at a new width. NULL presents the kept
	 * paint again. */
	bool (*repaint)(void *arg);
	void *repaint_arg;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_sink_band_ctx(const struct fyai_sink_band *o)
{
	return o->ctx;
}

#endif
