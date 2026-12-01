/* SPDX-License-Identifier: MIT */
/*
 * Built-in event source `agents`. Routes messages sent from other sessions or
 * the user (`fyai session send`, `fleet` tool send) through the event core as
 * kind `message` (see doc/event-sources-sdd.md, "The agents as a built-in
 * source").
 */
#ifndef FYAI_AGENTS_SOURCE_H
#define FYAI_AGENTS_SOURCE_H

#include <stdbool.h>

#include "fyai_evcore.h"

struct fyai_ctx;

struct fyai_agents_source {
	struct fyai_evcore ev;
	struct fyai_ctx *session;
	bool ready;			/* kinds and policy initialized */
	unsigned long seq;		/* local fallback message ID counter */
	/* Invoked when message @id's turn is published (server-assigned IDs). */
	void (*published)(void *data, const char *id);
	/* Invoked when message @id expires past `events.max_age`. */
	void (*expired)(void *data, const char *id);
	void *data;
	/* Outcome of the last message: rejection diagnostic or route drop. */
	char why[256];
	bool dropped;
};

/*
 * Submit message @text from display name @from (authenticated by server-stamped
 * @principal) into the `agents` event source. Uses server-assigned @id, or
 * synthesizes a local ID when @id is NULL. Invokes @published(@data, id) when
 * the containing turn is published and @expired(@data, id) if delivery exceeds
 * `events.max_age` (only for server-assigned IDs).
 *
 * Returns NULL if accepted, or a diagnostic string on rejection or route drop
 * (pointing into @as->why or static storage).
 */
const char *fyai_agents_source_message(struct fyai_agents_source *as,
				       struct fyai_ctx *ctx,
				       const char *principal, const char *from,
				       const char *text, const char *id,
				       void (*published)(void *, const char *),
				       void (*expired)(void *, const char *),
				       void *data);

/*
 * Return the event core for `agents`, initializing kinds and policy on first
 * call. Used by `/event` to inject synthetic events.
 */
struct fyai_evcore *fyai_agents_source_core(struct fyai_agents_source *as,
					    struct fyai_ctx *ctx);

/* Release resources held by @as prior to session teardown. */
void fyai_agents_source_release(struct fyai_agents_source *as);

#endif /* FYAI_AGENTS_SOURCE_H */
