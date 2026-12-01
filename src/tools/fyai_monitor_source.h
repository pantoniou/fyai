/* SPDX-License-Identifier: MIT */
/*
 * Built-in `monitor` event source (doc/event-sources-sdd.md): emits `lines`,
 * `ended`, and `restarted` events through fyai_evcore with the monitor name
 * as principal.
 */
#ifndef FYAI_MONITOR_SOURCE_H
#define FYAI_MONITOR_SOURCE_H

#include <stdbool.h>

#include "fyai_evcore.h"

struct fyai_ctx;

struct fyai_monitor_source {
	struct fyai_evcore ev;
	struct fyai_ctx *session;
	bool ready;			/* the kinds and the policy are set */
	unsigned long seq;		/* for the ids of the events */
};

/* How a monitor ended: the state of the kind `ended`. */
enum fyai_monitor_end {
	FYAI_MONITOR_ENDED,	/* the command ended */
	FYAI_MONITOR_FAILED,	/* it ended with a failure */
	FYAI_MONITOR_LIMIT,	/* its time limit passed */
	FYAI_MONITOR_STOPPED,	/* it sent too many events: a firehose */
	FYAI_MONITOR_SHELL,	/* a command in the background ended */
};

/*
 * The core of the source of @ctx, made with its kinds and the policy of
 * `monitor.events` the first time. With no setting, a monitor is trusted as
 * the owner is, as the model started it, and every event reaches the model.
 */
struct fyai_evcore *fyai_monitor_source_core(struct fyai_ctx *ctx);

/* The lines @text of the monitor @name, as one event. */
void fyai_monitor_source_lines(struct fyai_ctx *ctx, const char *name,
			       const char *text);

/*
 * The end of the monitor @name: @seconds is its limit for `limit`, @events
 * the most events for `stopped`, and @status the result of a command in the
 * background for `shell`.
 */
void fyai_monitor_source_ended(struct fyai_ctx *ctx, const char *name,
			       enum fyai_monitor_end how, long long seconds,
			       long long events, const char *status);

/* Release what the source holds, before its session goes. */
void fyai_monitor_source_release(struct fyai_ctx *ctx);

#endif /* FYAI_MONITOR_SOURCE_H */
