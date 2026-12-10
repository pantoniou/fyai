/*
 * fyai_session.h - session commands (/clear, /compact, /model, /context)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_SESSION_H
#define FYAI_SESSION_H

#include "fyai.h"

/* Cancel and release side questions before the interactive loop closes. */
void fyai_session_btw_close(struct fyai_ctx *ctx);
/* Forget the side questions of a parent in a forked child, without ending them. */
void fyai_session_btw_abandon(struct fyai_ctx *ctx);
/* Ask @question on a side branch, in a tile of the work pane. */
int fyai_session_btw(struct fyai_ctx *ctx, const char *question);

/*
 * Shared backends for the interactive slash commands and their CLI verb
 * forms (fyai clear|compact|context). Each performs one session operation
 * against the open ctx; persistence goes through the usual publish path
 * (skipped under --transient).
 */

/* Reset the conversation: head -> null (durable), fresh system turn when a
 * request session is live. The caller presents the result. */
int fyai_session_clear(struct fyai_ctx *ctx);

/* Summarize the history with one model call and restart the chain from the
 * summary; @hint optionally focuses the summary. Needs request credentials. */
int fyai_session_compact(struct fyai_ctx *ctx, const char *hint);
int fyai_session_auto_compact(struct fyai_ctx *ctx);

/*
 * Set the branch description to a title. Uses @text if non-empty; otherwise
 * generates one via a model call (`title/prompt`, capped at `title/max_chars`)
 * and, when @summary is true, makes a second unpersisted call for a summary
 * (`title/summary_prompt`). Interns outputs in @gb into @titlep and @summaryp
 * (NULL if omitted). Returns 0, or -1 on error.
 */
int fyai_session_title(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		       const char *text, bool summary, const char **titlep,
		       const char **summaryp);

/*
 * If `title/auto` is enabled, spawn `fyai title` to auto-title an untitled
 * `session/` branch after an exchange is published. Runs at most once per
 * process; skipped for user-titled branches, sub-agents, and transient runs.
 * Detached for interactive sessions, synchronous for non-interactive runs
 * under credential isolation. Errors are logged via trace only.
 */
void fyai_session_title_auto(struct fyai_ctx *ctx);

/* Return true when compaction uses a Responses input trigger. */
bool fyai_session_compact_v2(const struct fyai_cfg *cfg);

/*
 * Select the model @name: resolve it against the catalogue, rebuild the
 * request state of a live session, and store it in the branch configuration.
 * A @live session must have a credential for the new provider; a verb only
 * stores the choice. A failure leaves the configuration as it was. The
 * caller presents the result.
 */
int fyai_session_model(struct fyai_ctx *ctx, const char *name, bool live);
/*
 * Send the next requests with the model @name, as fyai_session_model does
 * for a live session, but store nothing: the configuration keeps its model.
 * fyai decide switches between the models of its deciders with it.
 */
int fyai_session_model_use(struct fyai_ctx *ctx, const char *name);

/*
 * Switch to the API grammar @arg: resolve the endpoint of the same provider
 * for it, rebuild the request state, and store it. With no @arg, or the
 * grammar in use, nothing changes. A @live session must have a credential
 * for the provider. The caller presents the result.
 */
int fyai_session_api(struct fyai_ctx *ctx, const char *arg, bool live);

/*
 * The context fill and the token estimate of the session, built in @gb: the
 * model, the provider, the grammar, the window, the prompt, and the output
 * allowance.
 */
fy_generic fyai_session_context_data(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb);

/* Return the active context window, or zero if it is not specified. */
long long fyai_context_window(struct fyai_ctx *ctx);

/* Where a measured prompt size came from. */
enum fyai_context_source {
	FYAICS_NONE,		/* nothing measured yet */
	FYAICS_LAST_CALL,	/* provider usage from a call in this process */
	FYAICS_STORED,		/* provider usage stored on the turn chain */
};

/* Prompt sizes from provider usage and the current byte estimate. */
struct fyai_context_prompt {
	long long measured;
	long long estimated;
	long long prompt;
	enum fyai_context_source source;
	bool from_estimate;
};

/* Fill @out for the turn chain ending at @head. */
void fyai_context_prompt_at(struct fyai_ctx *ctx, fy_generic head,
			    struct fyai_context_prompt *out);

/* Human-readable name for @source ("last call", "stored", "none"). */
const char *fyai_context_source_name(enum fyai_context_source source);

/* Limit the configured output allowance to the available context space. */
long long fyai_context_output_tokens(struct fyai_ctx *ctx, long long prompt,
				     long long window);

/* Overview: model/provider selection, request shaping, auth, token usage. */
/*
 * The overview of the session, built in @gb: the model selection, request
 * shaping, and context fill, with the login under `auth` and the token use
 * under `usage`.
 */
fy_generic fyai_session_status_data(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb);
/*
 * Switch the live session to @name: the conversation, the configuration, the
 * authentication and the display change together, and a failure restores the
 * branch that was there. @create makes a branch that is absent. @keep_head
 * selects the branch for this invocation only, which publishes nothing. The
 * caller reports the switch.
 */
/* Return true if active work (turn, tools, agent, or question) is running. */
bool fyai_session_working(struct fyai_ctx *ctx);
/*
 * Take what another invocation stored on the branch of this idle session:
 * its turns show in the transcript and go with the next request, and a
 * configuration that changed applies. Returns 0, or -1 with a diagnostic.
 */
int fyai_session_follow(struct fyai_ctx *ctx);
int fyai_session_refresh_credentials(struct fyai_ctx *ctx);
/* Hand off active session to server and exec @next ("" = new, else target). */
int fyai_session_leave(struct fyai_ctx *ctx, const char *next);
/*
 * Publish what a terminal needs to bring this session back, as the `resume`
 * member of the session store: the branch and the directory it started in, or
 * null when the session has nothing stored to resume. The process with the
 * terminal reports it (OSC 7577, see fyai_ui.c); a worker has no terminal and
 * only publishes. Idempotent, so any point that may have changed the branch
 * can call it.
 */
void fyai_session_resume_publish(struct fyai_ctx *ctx);

int fyai_session_branch_switch(struct fyai_ctx *ctx, const char *name,
			       bool create, bool keep_head);

/*
 * Dispatch one REPL line starting with '/'. Returns 1 when the session
 * should end (/exit, /quit), 0 otherwise (handled, even on error - the
 * line never reaches the model).
 */
int fyai_session_slash(struct fyai_ctx *ctx, const char *line);

/*
 * Refresh the interactive footer with the session
 * settings: model, provider, api grammar, effort/summary or temperature, and
 * the context fill. No-op outside an interactive markdown tty session.
 */
void fyai_session_banner_update(struct fyai_ctx *ctx);
/*
 * Start or end a turn: write the member "turn" of the session store, whether
 * a turn runs and its start as milliseconds of the real-time clock.
 */
void fyai_session_turn_set(struct fyai_ctx *ctx, bool busy);
/*
 * Say how many lines that the client queued during a turn the worker has
 * taken: the client keeps the others in its queue, which shows them.
 */
struct fyai_pstatus;
/* Publish the status the model reports; a NONE state removes it. */
/* Set the status again from the last program_status call of the exchange. */
void fyai_session_pstatus_restore(struct fyai_ctx *ctx);
void fyai_session_pstatus_set(struct fyai_ctx *ctx, const struct fyai_pstatus *st);
/*
 * Publish the child record @id of the status, or remove it with a NULL @st.
 * The process that owns the terminal reports the records of the store.
 */
void fyai_session_pstatus_child(struct fyai_ctx *ctx, const char *id,
				const struct fyai_pstatus *st);
/*
 * The status in force: what the model set, else what the session knows (a
 * question is blocked, a turn is working, the rest idle). Never NONE.
 */
void fyai_session_pstatus_current(struct fyai_ctx *ctx, struct fyai_pstatus *st);
void fyai_session_queued_set(struct fyai_ctx *ctx, long long taken);
/* Notify remote clients whether an active command is reading stdin lines. */
void fyai_session_input_set(struct fyai_ctx *ctx, bool input);
/*
 * Write the member "head" of the session store from the branch entry that
 * the context adopted: {updated, op}, or null for none. A renderer that has
 * no arena reads the stored turns again when it changes.
 */
void fyai_session_head_set(struct fyai_ctx *ctx, fy_generic entry);
/*
 * The values of the header and the status, for the session store of the UI
 * model (src/front/fyai_uimodel.h): data, without templates, colours or escapes.
 */
fy_generic fyai_session_values(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb);
/*
 * Expand the header and the status templates from @values, the session store,
 * for a page with the layout @layout. The caller frees @top and @bottom.
 */
int fyai_session_header_format(struct fyai_ctx *ctx, fy_generic values,
			       const char *layout, char **top, char **bottom);
/* Total the stored usage of the conversation again after a head change. */
void fyai_usage_sync(struct fyai_ctx *ctx);
/*
 * Total the usage of the sub-agent branches below the current branch, without
 * the turns that an agent shares with the conversation. @nagents gets the
 * number of agent branches.
 */
void fyai_usage_agents(struct fyai_ctx *ctx, struct fyai_usage_sum *sum,
		       int *nagents);

struct fyai_tmpl_var {
	const char *key;
	const char *val;
};

/* The caller owns the expanded template and literal Markdown strings. */
char *fyai_prompt_expand(const char *tmpl, const struct fyai_tmpl_var *vars,
			size_t nvars);
char *fyai_prompt_literal(const char *text);
/* Render a header template expansion to one row; NULL to use the source. */
char *fyai_prompt_row_markdown(struct fyai_cfg *cfg, const char *text);

/* Read one edited line through the active frontend. */
char *fyai_readline(struct fyai_ctx *ctx, const char *prompt);

/*
 * Whether a slash line may run while a model turn is in flight. Reads of
 * stored state and the work-pane controls run now; a mutation of the
 * session, the configuration, or live work waits behind the turn. Idle
 * sessions run every line. Unknown or ambiguous lines never run early:
 * the dispatcher reports them once the turn is done.
 */
bool fyai_session_slash_immediate(struct fyai_ctx *ctx, const char *line,
				  bool busy);

struct fytim_completions;
void fyai_session_completion(struct fyai_ctx *ctx, const char *buf,
			     struct fytim_completions *comps);


#endif
