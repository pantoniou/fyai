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
	bool ready;			/* kinds and policy initialized */
	unsigned long seq;		/* monotonic event ID counter */
};

/* Termination reason reported by `ended` events. */
enum fyai_monitor_end {
	FYAI_MONITOR_ENDED,	/* command exited cleanly */
	FYAI_MONITOR_FAILED,	/* command exited with error */
	FYAI_MONITOR_LIMIT,	/* time limit expired */
	FYAI_MONITOR_STOPPED,	/* event rate limit exceeded */
	FYAI_MONITOR_SHELL,	/* background shell command exited */
	FYAI_MONITOR_KILLED,	/* the user stopped it */
};

/*
 * Return the `monitor` event core for @ctx, lazily initializing its kinds
 * and `monitor.events` policy. Defaults to owner trust with all events waking
 * the model.
 */
struct fyai_evcore *fyai_monitor_source_core(struct fyai_ctx *ctx);

/* Emit a `lines` event containing @text for monitor @name. */
void fyai_monitor_source_lines(struct fyai_ctx *ctx, const char *name,
			       const char *text);

/*
 * Emit an `ended` event for monitor @name: @seconds gives the timeout for
 * FYAI_MONITOR_LIMIT, @events the cap for FYAI_MONITOR_STOPPED, and @status
 * the exit summary for FYAI_MONITOR_SHELL.
 */
void fyai_monitor_source_ended(struct fyai_ctx *ctx, const char *name,
			       enum fyai_monitor_end how, long long seconds,
			       long long events, const char *status);

/*
 * Emit a `restarted` event after session recovery; @what is "monitor" or "shell".
 */
void fyai_monitor_source_restarted(struct fyai_ctx *ctx, const char *name,
				   const char *what);

/* Release event-core resources before @ctx teardown. */
void fyai_monitor_source_release(struct fyai_ctx *ctx);

#endif /* FYAI_MONITOR_SOURCE_H */
