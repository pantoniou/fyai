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
	bool ready;			/* the kinds and the policy are set */
	unsigned long seq;		/* for the ids of the messages */
	/* The turn of the message @id was published; with an ack id only. */
	void (*published)(void *data, const char *id);
	void *data;
	/* What the last message came to: the reason it was rejected, or
	 * that a route dropped it. */
	char why[256];
	bool dropped;
};

/*
 * The message @text of @from, sent by @principal (stamped by the server, not
 * by the sender), as an event. @id is the id that the server gave it, or NULL
 * for one made here; @published is called when the turn that holds the
 * message is published, if the server gave an id. Return NULL when the core
 * took it, or the reason it did not: a rejection or a drop by a route.
 */
const char *fyai_agents_source_message(struct fyai_agents_source *as,
				       struct fyai_ctx *ctx,
				       const char *principal, const char *from,
				       const char *text, const char *id,
				       void (*published)(void *, const char *),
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
