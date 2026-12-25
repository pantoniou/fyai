/*
 * fyai_sub.h - provider subscriptions and their usage meters
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The interface between the core and a subscription. A subscription lives in
 * one file and exports one table, as a provider grammar does. The core
 * reaches it through fyai_sub_of() or fyai_sub_for_provider(); nothing else
 * names one.
 *
 *   ChatGPT            fyai_sub_chatgpt.c
 *   Claude Code CLI    fyai_sub_claude.c
 *   OpenCode Go        fyai_sub_go.c
 *
 * The meters are rows: provider, window, percent, observed_at, and whichever
 * of plan, status, duration_s and resets_at the subscription reports.
 */

#ifndef FYAI_SUB_H
#define FYAI_SUB_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai.h"
#include "fyai_buf.h"

struct fyai_codex_query;
struct fyai_sub;
struct fyai_usage_request;
typedef void (*fyai_usage_complete_fn)(struct fyai_usage_request *request,
				       void *userdata);

/* One query of the meters. A backend reads and writes it. */
struct fyai_usage_request {
	struct fyai_ctx *ctx;
	const struct fyai_sub *sub;
	fyai_usage_complete_fn complete;
	void *userdata;
	struct fyai_buf body;		/* the reply, from fyai_sub_body_add() */
	const char *provider;		/* interned in the configuration */
	enum fyai_access_policy access_policy;
	void *state;			/* state_size bytes of the backend */
	bool done;
	bool cancelled;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *
fyai_usage_request_ctx(const struct fyai_usage_request *o)
{
	return o->ctx;
}

struct fyai_sub {
	const char *name;
	size_t state_size;
	/* Without meters, a command shows the usage that fyai recorded. */
	bool recorded_fallback;

	/* True when this subscription serves the requests of @cfg. */
	bool (*serves)(const struct fyai_cfg *cfg);
	/*
	 * The configuration that asks for the meters of @provider, in @out:
	 * 1 when this subscription is that of @provider, 0 when not, -1 with
	 * a diagnostic.
	 */
	int (*target)(struct fyai_ctx *ctx, const char *provider,
		      struct fyai_cfg *out);
	/*
	 * Start the query; it ends with fyai_sub_complete() from the event
	 * loop. NULL, or why it cannot start.
	 */
	const char *(*start)(struct fyai_usage_request *request,
			     const struct fyai_cfg *cfg);
	/*
	 * The rows of an ended query. NULL, or why there are none; it raises
	 * no diagnostic, so that the footer can ask quietly.
	 */
	const char *(*collect)(struct fyai_usage_request *request,
			       struct fy_generic_builder *gb, fy_generic *rows);
	/* Stop an unfinished query; it still ends. */
	void (*cancel)(struct fyai_usage_request *request);
	/* Release what the state holds. */
	void (*release)(struct fyai_usage_request *request);
	/* The name of the subscription in the footer, before its @rows. */
	const char *(*title)(struct fy_generic_builder *gb, fy_generic rows);
	/* The footer name when there are no meters; NULL shows nothing. */
	const char *(*plan)(struct fyai_ctx *ctx,
			    struct fy_generic_builder *gb);
};

extern const struct fyai_sub fyai_sub_chatgpt;
extern const struct fyai_sub fyai_sub_claude;
extern const struct fyai_sub fyai_sub_go;

/* The subscription that serves @cfg, or NULL. */
const struct fyai_sub *fyai_sub_of(const struct fyai_cfg *cfg);
/*
 * The subscription of @provider with its configuration in @out: 1 with
 * @subp set, 0 when the provider has none, -1 with a diagnostic.
 */
int fyai_sub_for_provider(struct fyai_ctx *ctx, const char *provider,
			  struct fyai_cfg *out, const struct fyai_sub **subp);

/*
 * Query @sub with @cfg on the event loop. The completion callback runs once;
 * the request is destroyed by the caller.
 */
struct fyai_usage_request *
fyai_usage_submit(struct fyai_ctx *ctx, const struct fyai_sub *sub,
		  const struct fyai_cfg *cfg,
		  fyai_usage_complete_fn complete, void *userdata);
bool fyai_usage_done(const struct fyai_usage_request *request);
/* True when a failed @request gives way to the recorded usage. */
bool fyai_usage_fallback(const struct fyai_usage_request *request);
/* Normalize the collected response into @out, raising the reason on failure. */
int fyai_usage_collect(struct fyai_usage_request *request,
		       struct fy_generic_builder *gb, fy_generic *out);
/* Cancel the query; completion still runs while the caller waits. */
void fyai_usage_cancel(struct fyai_usage_request *request);
void fyai_usage_destroy(struct fyai_usage_request *request);

/* What the backends share. */

/* Keep @len more bytes of the reply; false when it is too large. */
bool fyai_sub_body_add(struct fyai_usage_request *request, const void *data,
		       size_t len);
/* The query ended: run the completion callback, one time. */
void fyai_sub_complete(struct fyai_usage_request *request);
/* The short name of a window: from its length, else from its own name. */
void fyai_sub_window_label(const char *window, long long duration,
			   char *out, size_t size);

/*
 * The parsers of the backends. Each gives rows from the reply of its
 * subscription; an unknown window keeps its own name and the fields it
 * supplied.
 */
bool fyai_usage_go_parse(struct fy_generic_builder *gb, const char *provider,
			 const char *body, size_t len, long long observed_at,
			 fy_generic *out);
/* The answer of the Claude Code CLI to get_usage. */
bool fyai_usage_claude_parse(struct fy_generic_builder *gb, const char *body,
			     size_t len, long long observed_at,
			     fy_generic *out);
/* The account/rateLimits/read result of Codex. */
bool fyai_usage_codex_parse(struct fy_generic_builder *gb, const char *body,
			    size_t len, long long observed_at,
			    fy_generic *out);

/*
 * The limits of an ended @query in @bodyp, valid as long as @query, when
 * Codex is signed in to the account of @ctx. Return NULL or the reason.
 */
const char *fyai_sub_chatgpt_limits(struct fyai_ctx *ctx,
				    const struct fyai_codex_query *query,
				    struct fy_generic_builder *gb,
				    const char **bodyp);

/* The presentation of the rows. */

/*
 * Name the reset time @resets_at (RFC 3339) in the local time zone, with the
 * time left from @now. False when @resets_at cannot be read.
 */
bool fyai_usage_reset_format(const char *resets_at, long long now,
			     char *out, size_t size);
/* @rows with "resets", the local form of "resets_at", on each row. */
fy_generic fyai_usage_localize(struct fy_generic_builder *gb, fy_generic rows,
			       long long now);
/* The footer field of @title and its @rows: the percent used of each window. */
void fyai_usage_footer_format(const char *title, fy_generic rows,
			      char *out, size_t size);
/*
 * The footer field of the active subscription, or "" when none is active.
 * A stale field starts a refresh on the event loop, which repaints the
 * footer when it ends.
 */
const char *fyai_sub_footer(struct fyai_ctx *ctx);
/* Stop the refresh and free the footer state of @ctx. */
void fyai_sub_release(struct fyai_ctx *ctx);

#endif
