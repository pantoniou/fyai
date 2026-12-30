/* SPDX-License-Identifier: MIT */
#ifndef FYAI_AGENTS_H
#define FYAI_AGENTS_H

#include "fyai.h"
#include "fyai_uistream.h"

struct fyrpc_conn;
struct fytim_surface;

/* Called by a tool child from its top-level loop, before running an agent. */
int fyai_agents_enter(struct fyai_ctx *ctx);
void fyai_agents_leave(struct fyai_ctx *ctx, bool ok);
void fyai_agents_activity(struct fyai_ctx *ctx, const char *state);
struct fyai_pstatus;
/*
 * A sub-agent's own status: sent to the parent with the next event. Does
 * nothing in the root run, whose status is the footer.
 */
void fyai_agents_pstatus_set(struct fyai_ctx *ctx, const struct fyai_pstatus *st);
/* The percentage the agent of @branch reports, or -1. */
int fyai_agents_branch_progress(struct fyai_ctx *ctx, const char *branch);
/* The one-line status the agent of @branch reports, for its live head. */
bool fyai_agents_branch_pstatus_text(struct fyai_ctx *ctx, const char *branch,
				     char *buf, size_t size);
void fyai_agents_output(struct fyai_ctx *ctx);
bool fyai_agents_serve(struct fyai_ctx *ctx, struct fyrpc_conn *conn,
		       const char *method, fy_generic params, fy_generic id,
		       fy_generic *result, fy_generic *error);
/* Settle everything that named @conn; call it when that route has gone. */
void fyai_agents_conn_closed(struct fyai_ctx *ctx, struct fyrpc_conn *conn);
void fyai_agents_cleanup(struct fyai_ctx *ctx);
/*
 * Give the UI model of each sub-agent of this process to @emit: what is kept
 * now, then each change, as frames with the member "agent".
 */
void fyai_agents_ui_start(struct fyai_ctx *ctx, fyai_uistream_emit_fn emit,
			  void *data);
void fyai_agents_ui_stop(struct fyai_ctx *ctx);
fy_generic fyai_agents_rows(struct fyai_ctx *ctx, struct fy_generic_builder *gb);
unsigned long fyai_agents_generation(const struct fyai_ctx *ctx);
const char *fyai_agents_state(struct fyai_ctx *ctx, const char *branch);
bool fyai_agents_ambiguous(struct fyai_ctx *ctx, const char *name);
const char *fyai_agents_attached(const struct fyai_ctx *ctx);
const char *fyai_agents_model(const struct fyai_ctx *ctx);
/*
 * Read the model, execution id, and start time of @branch from the registry.
 * The model is borrowed and is valid until the record changes. Return false
 * and set NULL and zero values when the registry has no record.
 */
bool fyai_agents_branch_identity(struct fyai_ctx *ctx, const char *branch,
				 const char **model, long long *execution,
				 long long *started_ms);
const char *fyai_agents_zoom(struct fyai_ctx *ctx, const char *name, bool attach);
void fyai_agents_detach(struct fyai_ctx *ctx);
bool fyai_agents_input(struct fyai_ctx *ctx, const char *line);
/* The questions of agents waiting behind the one put to the user. */
size_t fyai_agents_questions_waiting(struct fyai_ctx *ctx);
/*
 * Give the agent of @execution a line that the user typed at it, or with a
 * NULL @line stop its turn. -1 when no live agent has the number.
 */
int fyai_agents_send(struct fyai_ctx *ctx, long long execution,
		     const char *line);
/*
 * Give the shell @name of the agent of @execution the @keys that the user
 * typed, or with NULL @keys close it. -1 when no live agent has the number.
 */
/*
 * Give the sub-agent of @branch a line. A line for one that does not run yet
 * waits for it.
 */
int fyai_agents_input_branch(struct fyai_ctx *ctx, const char *branch,
			     const char *line);
int fyai_agents_terminal(struct fyai_ctx *ctx, long long execution,
			 const char *name, const char *keys);
/* The size that the client draws the shell @name of the agent at. */
int fyai_agents_terminal_size(struct fyai_ctx *ctx, long long execution,
			      const char *name, int rows, int cols);
int fyai_agents_kill(struct fyai_ctx *ctx, const char *name);
/* Submit a message; the event loop reports the owner's queue acknowledgement. */
int fyai_agents_message(struct fyai_ctx *ctx, const char *name,
			const char *text, const char *receipt,
			const char *reply_to);
bool fyai_agents_message_pending(struct fyai_ctx *ctx, const char *receipt);
bool fyai_agents_message_cancel(struct fyai_ctx *ctx, const char *receipt);
/* Settle messages queued for a child that ended before admission. */
void fyai_agents_message_branch_closed(struct fyai_ctx *ctx, const char *branch);
fy_generic fyai_agents_message_rows(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb);
/* A child question is a named answer wait, distinct from its delivery receipt. */
int fyai_agents_ask_parent(struct fyai_ctx *ctx, const char *name,
			   const char *question);
bool fyai_agents_parent_ask_pending(struct fyai_ctx *ctx, const char *name);
bool fyai_agents_parent_ask_cancel(struct fyai_ctx *ctx, const char *name);
fy_generic fyai_agents_parent_ask_rows(struct fyai_ctx *ctx,
				       struct fy_generic_builder *gb);
bool fyai_agents_surface(struct fyai_ctx *ctx, const struct fytim_surface *sf);
bool fyai_agents_keys(struct fyai_ctx *ctx, const char *data, size_t len);
void fyai_agents_present(struct fyai_ctx *ctx);
unsigned int fyai_agents_detail(unsigned int relative_depth);

#endif
