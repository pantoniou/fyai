/* SPDX-License-Identifier: MIT */
/*
 * Built-in `subagents` event source (doc/event-sources-sdd.md): emits
 * `lifecycle` and `notice` events through fyai_evcore with the sub-agent
 * name as principal.
 */
#ifndef FYAI_SUBAGENTS_SOURCE_H
#define FYAI_SUBAGENTS_SOURCE_H

#include <stdbool.h>

#include "fyai_evcore.h"

struct fyai_ctx;

struct fyai_subagents_source {
	struct fyai_evcore ev;
	struct fyai_ctx *session;
	bool ready;			/* kinds and policy initialized */
	unsigned long seq;		/* monotonic event ID counter */
};

/* Sub-agent state reported by `lifecycle` events. */
enum fyai_subagent_state {
	FYAI_SUBAGENT_FINISHED,		/* completed; @text holds the report */
	FYAI_SUBAGENT_FAILED,		/* failed; @text holds optional reason */
	FYAI_SUBAGENT_RESTARTED,	/* resumed after session loss */
};

/* Message/question status reported by `notice` events. */
enum fyai_subagent_notice {
	FYAI_SUBAGENT_QUEUED,		/* agent_message queued */
	FYAI_SUBAGENT_NOT_QUEUED,	/* agent_message rejected/dropped */
	FYAI_SUBAGENT_WAITING,		/* blocked on ask_parent */
	FYAI_SUBAGENT_ASK_NOT_QUEUED,	/* ask_parent not queued */
};

/*
 * Return the `subagents` event core for @ctx, lazily initializing its kinds
 * and `subagents.events` policy. Defaults to owner trust with all events
 * waking the model.
 */
struct fyai_evcore *fyai_subagents_source_core(struct fyai_ctx *ctx);

/* Emit a `lifecycle` event for sub-agent @name; @text is the report or error. */
void fyai_subagents_source_lifecycle(struct fyai_ctx *ctx, const char *name,
				     enum fyai_subagent_state state,
				     const char *text);

/*
 * Emit a `notice` event for sub-agent @name; @ask names the ask_parent
 * question and @reason explains why it was not queued.
 */
void fyai_subagents_source_notice(struct fyai_ctx *ctx, const char *name,
				  enum fyai_subagent_notice state,
				  const char *ask, const char *reason);

/* Release event-core resources before @ctx teardown. */
void fyai_subagents_source_release(struct fyai_ctx *ctx);

#endif /* FYAI_SUBAGENTS_SOURCE_H */
