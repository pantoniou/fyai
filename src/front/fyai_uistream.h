/* SPDX-License-Identifier: MIT */
/*
 * The UI model as a stream of frames: the encoder that the owner of a model
 * runs, and the apply side of a mirror. A worker streams its model to its
 * clients, and a sub-agent streams its model to its parent.
 *
 *   {type: fyai, subtype: store, store, seq, root}
 *   {type: fyai, subtype: text, id, offset, data}
 *   {type: fyai, subtype: text, id, closed: true}
 */
#ifndef FYAI_UISTREAM_H
#define FYAI_UISTREAM_H

#include <stdbool.h>

#include "fyai_uimodel.h"

struct fyai_ctx;

/* Take one frame, borrowed for the call. */
typedef void (*fyai_uistream_emit_fn)(void *data, fy_generic frame);

struct fyai_uistream {
	struct fyai_ctx *source;	/* the context of the model */
	fyai_uistream_emit_fn emit;
	void *data;
};

/*
 * Give each change of the model of @s->source to @s->emit. Returns 0, or -1 when
 * the model takes no more consumers.
 */
int fyai_uistream_start(struct fyai_uistream *s);
void fyai_uistream_stop(struct fyai_uistream *s);

/*
 * The parts of a snapshot: each open text whole, and the root of a store when
 * it has one. Send the texts first, so that a store never names a text that
 * the mirror does not have.
 */
void fyai_uistream_texts(struct fyai_uistream *s);
void fyai_uistream_store(struct fyai_uistream *s, enum fyai_ui_store store);

/* Apply a store or text frame to the mirror of @ctx. */
int fyai_uistream_apply(struct fyai_ctx *ctx, fy_generic frame);

#endif
