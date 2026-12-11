/*
 * fyai_uistores.h - the UI model component
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_UISTORES_H
#define FYAI_UISTORES_H

#include <stdbool.h>
#include <stddef.h>
#include "fyai_event.h"

struct fyai_ctx;
struct fyai_diag;
struct fyai_loop;
struct fyai_uidraw;
struct fyai_uilog;
struct fyai_uimodel;
struct fyai_uitranscript;
struct fyai_uiwork;

/*
 * The state that renderers read: the model and its stores, the bands of the
 * display, the live document, the span of a command and the renderer of the
 * model. It stands on the loop and the diagnostics. The owner is struct
 * fyai_app; a view context that detaches from the UI keeps a copy of its own,
 * with no model.
 */
struct fyai_uistores {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_diag *diag;

	/* The state that renderers read (src/front/fyai_uimodel.h). */
	struct fyai_uimodel *uimodel;
	struct fyai_uiwork *uiwork;	/* the bands of the display (src/front/fyai_uiwork.h) */
	/* A copy that renders stored output: it has no UI model. */
	bool uimodel_detached;
	/*
	 * The process publishes the model and draws nothing: a remote worker,
	 * whose client draws the model it replicates.
	 */
	bool uidraw_off;
	/* A worker sends recording markers to its recording client. */
	void (*marker)(const char *label, void *data);
	void *marker_data;
	/* A mirror sends transcript output captured for a log entry. */
	void (*log_kept)(void *data, const char *request, char *kept);
	void *log_data;
	/* Count of mirrored commands whose stored turns have not arrived;
	 * the transcript view keeps live rows while this count is non-zero. */
	size_t commands_in_flight;
	/* A live document of a mirror ended, and the stored turns that hold
	 * its display output have not arrived. The transcript view keeps the
	 * live rows while this is set, as it does for the count above: the
	 * turns stored so far draw the call without what the document showed
	 * of it, such as its diff. The wait ends at a deadline, so a turn that
	 * is not stored cannot keep the rows for good. */
	fyai_event_ms_t stored_awaited_since;	/* when it was set, or 0 */
	struct fyai_uitranscript *uitranscript;	/* the live document (src/front/fyai_uitranscript.h) */
	struct fyai_uilog *uilog;	/* the span of a command (src/front/fyai_uilog.h) */
	struct fyai_uidraw *uidraw;	/* the renderer of the model (src/front/fyai_uidraw.h) */
};

void fyai_uistores_init(struct fyai_uistores *stores, struct fyai_loop *loop,
			struct fyai_diag *diag);
/* The renderers and stores of the parent are released elsewhere; forget none here. */
void fyai_uistores_abandon(struct fyai_uistores *stores);
/* Configure @copy, a view's store copy, to render stored output only:
 * it has no model, stores, or renderer of its own. */
void fyai_uistores_detach(struct fyai_uistores *copy);

/*
 * Accessors for store members used outside this module. Each accessor
 * accepts a NULL @ctx and treats it as a detached copy with no hooks
 * registered.
 */
bool fyai_uistores_detached(struct fyai_ctx *ctx);
bool fyai_uistores_draw_off(struct fyai_ctx *ctx);
void fyai_uistores_set_draw_off(struct fyai_ctx *ctx, bool off);
/* Send the recording marker @label through the hook, if there is one. */
void fyai_uistores_marker(struct fyai_ctx *ctx, const char *label);
void fyai_uistores_set_marker(struct fyai_ctx *ctx,
			      void (*fn)(const char *label, void *data),
			      void *data);
/* True when a hook captures transcript output for a log entry. */
bool fyai_uistores_keeps_log(struct fyai_ctx *ctx);
/* Transfer ownership of @kept to the log-capture hook, or free it. */
void fyai_uistores_log_kept(struct fyai_ctx *ctx, const char *request,
			    char *kept);
void fyai_uistores_set_log_kept(struct fyai_ctx *ctx,
				void (*fn)(void *data, const char *request,
					   char *kept),
				void *data);
size_t fyai_uistores_commands_in_flight(struct fyai_ctx *ctx);
void fyai_uistores_set_commands_in_flight(struct fyai_ctx *ctx, size_t n);
/* The longest the live rows wait for the stored turns of a document. */
#define FYAI_STORED_WAIT_MS 3000
bool fyai_uistores_stored_awaited(struct fyai_ctx *ctx);
void fyai_uistores_set_stored_awaited(struct fyai_ctx *ctx, bool awaited);

#endif
