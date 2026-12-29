/*
 * fyai_mcp_feed_fyai.c - the events of an MCP server, on the event core
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai_trace.h"
#include "fyai.h"
#include "fyai_app.h"
#include "fyai_config.h"
#include "fyai_decider.h"
#include "fyai_event.h"
#include "fyai_evcore.h"
#include "fyai_inbox.h"
#include "fyai_json.h"
#include "fyai_log.h"
#include "fyai_mcp_feed.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_mcp_state.h"
#include "fyai_selfjob.h"
#include "fyai_tools.h"
#include "fyai_transient.h"
#include "utils.h"

/* How long a decision of a route may take, by default, in seconds. */
#define MCP_DECIDE_TIMEOUT	120
/* The longest that a deferred event waits, in seconds. */
#define MCP_DEFER_MAX		(24 * 3600)

struct fyai_mcp_feed {
	struct fyai_evcore core;
	struct fyai_ctx *ctx;
	struct fyai_mcp *mc;
	struct fyai_mcp_ctx *server;
	/* The events that wait for a decision of their route, or its time. */
	struct mcp_decision *decisions;
};

static struct fyai_ctx *feed_ctx(const struct fyai_mcp_feed *feed)
{
	return feed->ctx;
}

/*
 * An event that waits for the decision of its route: a `fyai decide` child
 * runs the decider of the rule on the record. Then the decision drops the
 * event, defers it, replies with the bound reply action of its kind, or
 * wakes the model with the decision beside the data. A decision that fails
 * wakes, so a broken decider loses no event.
 */
struct mcp_decision {
	struct mcp_decision *next;
	struct fyai_mcp_feed *feed;
	struct fyai_selfjob *job;
	struct fyai_event_source *timer;	/* a deferred event */
	struct fyai_mcp_call_request *call;	/* a reply in flight */
	char *decider;
	char *record;				/* JSON */
	char *cursor;
	char *line;				/* the decision, for the model */
};

static void mcp_decision_unlink(struct mcp_decision *d)
{
	struct mcp_decision **link = &d->feed->decisions;

	while (*link && *link != d)
		link = &(*link)->next;
	if (*link)
		*link = d->next;
}

static void mcp_decision_free(struct mcp_decision *d)
{
	if (d->job)
		fyai_selfjob_cancel(d->job);
	if (d->timer)
		fyai_event_source_remove(d->timer);
	if (d->call) {
		fyai_mcp_call_cancel(d->call);
		fyai_mcp_call_destroy(d->call);
	}
	free(d->decider);
	free(d->record);
	free(d->cursor);
	free(d->line);
	free(d);
}

static void feed_drop_waiting(struct fyai_mcp_feed *feed)
{
	struct mcp_decision *d;

	while ((d = feed->decisions)) {
		feed->decisions = d->next;
		mcp_decision_free(d);
	}
}

/* The event goes to the model now, with the decision when there is one. */
static void mcp_decision_wake(struct mcp_decision *d)
{
	struct fyai_mcp *mc = d->feed->mc;
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record = gb ? fyut_parse_json_string(gb, d->record) : fy_invalid;

	if (fy_is_mapping(record))
		fyai_evcore_deliver(&d->feed->core, gb, record, d->cursor,
				    d->line);
	else
		fyai_diag_type(mc->diag, FYAIET_WARNING, "an event of MCP "
			       "server '%s' was lost; the server sends it again",
			       fyai_mcp_server_name(d->feed->server));
	mcp_decision_unlink(d);
	mcp_decision_free(d);
}

/*
 * The event was handled without the model: it is acknowledged with the
 * credit it held, and without a cursor, as a drop of a rule is.
 */
static void mcp_decision_handled(struct mcp_decision *d, const char *how)
{
	struct fyai_mcp_feed *feed = d->feed;
	struct fyai_mcp *mc = feed->mc;
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record = gb ? fyut_parse_json_string(gb, d->record) : fy_invalid;
	fy_generic id = fy_get(record, "id", fy_invalid);

	fyai_evcore_credit(&feed->core);
	if (!strcmp(how, "dropped"))
		feed->core.dropped++;
	if (gb && fy_is_string(id) && fyai_mcp_server_connected(feed->server))
		fyai_evcore_tell_handled(&feed->core, gb, fy_castp(&id, ""),
					 how);
	fyai_event_trace(feed_ctx(d->feed),
			 "%s '%s' of '%s' by the decider '%s'", how,
			 fy_castp(&id, "?"), fyai_mcp_server_name(feed->server),
			 d->decider);
	fyai_mcp_server_changed(mc);
	mcp_decision_unlink(d);
	mcp_decision_free(d);
}

static enum fyai_event_action mcp_decision_due(const struct fyai_event *ev)
{
	struct mcp_decision *d = ev->userdata;

	d->timer = NULL;		/* a one-shot timer retires itself */
	mcp_decision_wake(d);
	return FYAIEA_CONTINUE;
}

/* The call of the reply action is over; it is freed off its own stack. */
static void mcp_decision_reply_reap(void *data)
{
	struct mcp_decision *d = data;
	bool ok = false;

	(void)fyai_mcp_call_collect(d->call, &ok);
	fyai_mcp_call_destroy(d->call);
	d->call = NULL;
	if (ok) {
		mcp_decision_handled(d, "answered");
		return;
	}
	/* The reply failed: the model sees the event, and what was meant. */
	mcp_decision_wake(d);
}

static void mcp_decision_reply_done(struct fyai_mcp_call_request *request,
				    void *userdata)
{
	struct mcp_decision *d = userdata;
	struct fyai_mcp *mc = d->feed->mc;

	(void)request;
	if (fyai_event_defer(fyai_loop_get(mc->loop), mcp_decision_reply_reap, d))
		fyai_diag_type(mc->diag, FYAIET_WARNING, "the reply of a "
			       "decision of '%s' was not collected",
			       fyai_mcp_server_name(d->feed->server));
}

/* Answer with the bound reply action of the kind, if it has one. */
static bool mcp_decision_reply(struct mcp_decision *d,
			       struct fy_generic_builder *gb,
			       fy_generic record, fy_generic args)
{
	fy_generic kind = fy_get(record, "kind", fy_invalid);
	fy_generic id = fy_get(record, "id", fy_invalid);
	char *tool;

	tool = fyai_mcp_server_action_tool(d->feed->server,
					   fy_castp(&kind, ""), "reply");
	if (!tool)
		return false;
	d->call = fyai_mcp_call_submit(d->feed->mc, tool,
		fy_assoc(gb, args, "event", id), mcp_decision_reply_done, d);
	free(tool);
	return d->call != NULL;
}

/* The child gave its decision: carry it out. */
static void mcp_decision_done(void *data, int status, const char *out)
{
	struct mcp_decision *d = data;
	struct fyai_mcp *mc = d->feed->mc;
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);
	fy_generic answer, choice, args, record, secs;
	const char *name, *json;
	long long seconds;

	d->job = NULL;			/* the job frees itself after this */
	answer = gb && status == 0 ? fyut_parse_json_string(gb, out) : fy_invalid;
	choice = fy_get(answer, "decision", fy_invalid);
	if (!fy_is_string(choice)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s': the "
			       "decider '%s' gave no decision (%s); the event "
			       "wakes the model",
			       fyai_mcp_server_name(d->feed->server), d->decider,
			       status < 0 ? "it took too long" :
			       fy_is_string(fy_get(answer, "error", fy_invalid)) ?
			       fy_get(answer, "error", "failed") : "it failed");
		d->line = strdup(fy_sprintfa("The decider %s gave no decision.",
					      d->decider));
		mcp_decision_wake(d);
		return;
	}
	d->feed->core.decided++;
	name = fy_castp(&choice, "");
	args = fy_get(answer, "arguments", fy_map_empty);
	json = fyut_emit_json_string(gb, args);
	d->line = strdup(fy_sprintfa("The decider %s chose %s: %s", d->decider,
				      name, json ? json : "{}"));
	if (!strcmp(name, "drop")) {
		mcp_decision_handled(d, "dropped");
		return;
	}
	record = fyut_parse_json_string(gb, d->record);
	if (!strcmp(name, "reply") && fy_is_mapping(record) &&
	    mcp_decision_reply(d, gb, record, args))
		return;
	if (!strcmp(name, "defer")) {
		secs = fy_get(args, "seconds", fy_invalid);
		seconds = fy_generic_is_int(secs) ? fy_cast(secs, 0LL) : 0;
		if (seconds < 0)
			seconds = 0;
		if (seconds > MCP_DEFER_MAX)
			seconds = MCP_DEFER_MAX;
		if (seconds && el &&
		    !fyai_event_add_timer(el, seconds * 1000, 0,
					  mcp_decision_due, d, &d->timer))
			return;
	}
	mcp_decision_wake(d);
}

/* Start the decider of @rule on @record; the event waits for it. */
static void mcp_decision_start(struct fyai_mcp_feed *feed,
			       struct fy_generic_builder *gb, fy_generic rule,
			       fy_generic record, const char *cursor)
{
	struct fyai_mcp *mc = feed->mc;
	const char *name = fyai_mcp_server_name(feed->server);
	struct fyai_ctx *ctx = feed_ctx(feed);
	fy_generic decider = fy_get(rule, "decide", fy_invalid);
	long long timeout = fy_get(rule, "timeout", (long long)MCP_DECIDE_TIMEOUT);
	const char *json, *spec, *why = NULL;
	struct mcp_decision *d;
	fy_generic resolved;

	/*
	 * The child is given what this session resolved, the decider and where
	 * its requests go: the settings of this invocation are not stored.
	 */
	resolved = fyai_decider_get(feed_ctx(feed)->cfg, gb, fy_castp(&decider, ""), &why);
	spec = fy_is_mapping(resolved) ? fyut_emit_json_string(gb, resolved) : NULL;
	d = calloc(1, sizeof(*d));
	json = fyut_emit_json_string(gb, record);
	if (!d || !json || !spec)
		goto lost;
	d->feed = feed;
	d->decider = strdup(fy_castp(&decider, ""));
	d->record = strdup(json);
	d->cursor = cursor && *cursor ? strdup(cursor) : NULL;
	if (!d->decider || !d->record || (cursor && *cursor && !d->cursor))
		goto lost;
	d->next = feed->decisions;
	feed->decisions = d;
	d->job = fyai_selfjob_decide_start(ctx, spec, d->record, fy_seq_empty,
					   timeout > 0 ? timeout * 1000 : 0,
					   mcp_decision_done, d);
	if (!d->job) {
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s': the "
			       "decider '%s' could not start; the event wakes "
			       "the model", name, d->decider);
		mcp_decision_wake(d);
	}
	return;
lost:
	if (d) {
		free(d->decider);
		free(d->record);
		free(d->cursor);
		free(d);
	}
	/* The credit returns; the event comes again when the server resends. */
	fyai_evcore_credit(&feed->core);
	fyai_diag_type(mc->diag, FYAIET_WARNING, "an event of MCP server '%s' "
		       "could not be decided%s%s", name, why ? ": " : "",
		       why ? why : "");
}

/* The operations of the event core for an MCP server. */

static struct fyai_mcp_feed *feed_of_core(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_mcp_feed, core);
}

static const char *feed_ev_name(const struct fyai_evcore *core)
{
	return fyai_mcp_server_name(feed_of_core(core)->server);
}

static struct fyai_ctx *feed_ev_ctx(struct fyai_evcore *core)
{
	return feed_ctx(feed_of_core(core));
}

static struct fy_generic_builder *feed_ev_transient(struct fyai_evcore *core)
{
	return fyai_transient_get(feed_of_core(core)->mc->transient);
}

static struct fy_generic_builder *feed_ev_arena(struct fyai_evcore *core)
{
	return feed_ctx(feed_of_core(core))->arena->gb;
}

static struct fyai_diag *feed_ev_diag(struct fyai_evcore *core)
{
	return feed_of_core(core)->mc->diag;
}

static struct fyai_cfg *feed_ev_cfg(struct fyai_evcore *core)
{
	return feed_ctx(feed_of_core(core))->cfg;
}

/* Find the event core for @name (active or in detached grace period). */
static struct fyai_evcore *feed_ev_find(void *owner, const char *name)
{
	struct fyai_mcp_feed *feed = fyai_mcp_server_feed(owner, name);

	return feed ? &feed->core : NULL;
}

static void feed_ev_ack(struct fyai_evcore *core, struct fy_generic_builder *gb,
			const char *id, const char *cursor, const char *branch,
			bool published)
{
	struct fyai_mcp_ctx *server = feed_of_core(core)->server;

	/* The cursor is stored, not sent; the source may be told the outcome. */
	fyai_mcp_server_outcome(server, gb, id, published ?
				"published" : "dropped", cursor, branch, NULL);
	fyai_mcp_server_room(server);
}

static void feed_ev_reject(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, fy_generic params,
			   fy_generic problems)
{
	fy_generic id = fy_get(params, "id", fy_null);

	if (fy_is_string(id))
		fyai_mcp_server_rejected(feed_of_core(core)->server, gb,
					 fy_castp(&id, ""), problems);
}

static void feed_ev_handled(struct fyai_evcore *core,
			    struct fy_generic_builder *gb, const char *id,
			    long long credits, const char *how)
{
	struct fyai_mcp_ctx *server = feed_of_core(core)->server;
	bool expired = !strcmp(how, "expired");
	bool superseded = !strcmp(how, "superseded");

	(void)credits;
	fyai_mcp_server_outcome(server, gb, id,
				expired || superseded ? "dropped" : how, NULL,
				NULL, expired ? "expired" :
				superseded ? "superseded" : NULL);
	fyai_mcp_server_room(server);
}

static void feed_ev_duplicate(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, const char *id)
{
	fyai_mcp_server_outcome(feed_of_core(core)->server, gb, id,
				"duplicate", NULL, NULL, NULL);
}

static bool feed_ev_overflow(struct fyai_evcore *core)
{
	return fyai_mcp_server_full(feed_of_core(core)->server);
}

static void feed_ev_publish(struct fyai_evcore *core)
{
	fyai_mcp_server_changed(feed_of_core(core)->mc);
}

static bool feed_ev_has_conv(struct fyai_evcore *core)
{
	return feed_ctx(feed_of_core(core))->mcp_conv_sink != NULL;
}

static int feed_ev_conv_sink(struct fyai_evcore *core, const char *id,
			     const char *branch, const char *from, char *text,
			     void (*ack)(void *, bool), void *ackdata,
			     const struct fyai_event_age *age)
{
	struct fyai_ctx *ctx = feed_ctx(feed_of_core(core));

	return ctx->mcp_conv_sink(ctx->mcp_conv_sink_data, feed_ev_name(core),
				  id, branch, from, text, ack, ackdata, age);
}

static void feed_ev_decide(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, fy_generic rule,
			   fy_generic record, const char *cursor)
{
	mcp_decision_start(feed_of_core(core), gb, rule, record, cursor);
}

static void feed_ev_answer_line(struct fyai_evcore *core, FILE *mf,
				const char *kind, const char *id)
{
	fyai_mcp_server_answer_line(feed_of_core(core)->server, mf, kind, id);
}

static const struct fyai_evcore_ops feed_ev_ops = {
	.resends = true,
	.noun = "MCP server",
	.name = feed_ev_name,
	.session = feed_ev_ctx,
	.transient = feed_ev_transient,
	.arena = feed_ev_arena,
	.diag = feed_ev_diag,
	.cfg = feed_ev_cfg,
	.find = feed_ev_find,
	.ack = feed_ev_ack,
	.reject = feed_ev_reject,
	.handled = feed_ev_handled,
	.duplicate = feed_ev_duplicate,
	.overflow = feed_ev_overflow,
	.publish = feed_ev_publish,
	.has_conv = feed_ev_has_conv,
	.conv_sink = feed_ev_conv_sink,
	.decide = feed_ev_decide,
	.answer_line = feed_ev_answer_line,
};

/* The operations of the client on a feed. */

static struct fyai_mcp_feed *feed_create(void *data, struct fyai_mcp *mc,
					 struct fyai_mcp_ctx *server)
{
	struct fyai_mcp_feed *feed;

	feed = calloc(1, sizeof(*feed));
	if (!feed)
		return NULL;
	feed->ctx = data;
	feed->mc = mc;
	feed->server = server;
	fyai_evcore_init(&feed->core, &feed_ev_ops, mc);
	/* Not the all-zero word: that is an empty sequence. */
	feed->core.kinds = fy_map_empty;
	return feed;
}

static void feed_release(struct fyai_mcp_feed *feed)
{
	fyai_evcore_release(&feed->core);
}

static void feed_destroy(struct fyai_mcp_feed *feed)
{
	if (!feed)
		return;
	feed_drop_waiting(feed);
	feed_release(feed);
	free(feed);
}

static int feed_policy(struct fyai_mcp_feed *feed, fy_generic config)
{
	return fyai_evcore_policy(&feed->core, config);
}

static void feed_distrust(struct fyai_mcp_feed *feed)
{
	feed->core.trust = "anyone";
}

static void feed_set_window(struct fyai_mcp_feed *feed, long long window)
{
	feed->core.window = window < 2 ? FYAI_EVCORE_CREDITS :
					 (unsigned int)window;
	feed->core.credits = feed->core.window;
}

static unsigned int feed_window(struct fyai_mcp_feed *feed)
{
	return fyai_evcore_window(&feed->core);
}

static unsigned int feed_credits(struct fyai_mcp_feed *feed)
{
	return feed->core.credits;
}

static void feed_refill(struct fyai_mcp_feed *feed)
{
	feed->core.credits = fyai_evcore_window(&feed->core);
}

static void feed_paused(struct fyai_mcp_feed *feed)
{
	feed->core.paused++;
}

static void feed_set_per_kind(struct fyai_mcp_feed *feed, bool per_kind)
{
	feed->core.per_kind = per_kind;
}

static void feed_set_kinds(struct fyai_mcp_feed *feed, fy_generic kinds,
			   bool listed)
{
	feed->core.kinds = kinds;
	feed->core.listed = listed;
}

static fy_generic feed_kinds(struct fyai_mcp_feed *feed)
{
	return feed->core.kinds;
}

static bool feed_listed(struct fyai_mcp_feed *feed)
{
	return feed->core.listed;
}

static void feed_receive(struct fyai_mcp_feed *feed,
			 struct fy_generic_builder *gb, fy_generic params)
{
	fyai_evcore_receive(&feed->core, gb, params);
}

static int feed_inject(struct fyai_mcp_feed *feed,
		       struct fy_generic_builder *gb, const char *kind,
		       const char *id, fy_generic data, const char **idp)
{
	struct fyai_evcore *core = &feed->core;
	struct fyai_diag *diag = feed->mc->diag;
	const char *name = fyai_mcp_server_name(feed->server);
	unsigned long rejected;
	char made[48];
	int rc;

	if (!id) {
		snprintf(made, sizeof(made), "manual-%lu-%ld",
			 core->received + core->rejected + 1, (long)time(NULL));
		id = made;
	}
	fyai_diag_check(diag, !fyai_evcore_seen(core, id), err,
			"mcp: '%s' has an event '%s' already", name, id);
	rc = fyai_evcore_manual_add(core, id);
	fyai_diag_check(diag, rc != -1, err,
			"mcp: %d events that you made wait already",
			FYAI_EVCORE_MANUAL);
	fyai_diag_check(diag, !rc, err, "mcp: cannot keep the event");
	rejected = core->rejected;
	fyai_evcore_receive(core, gb, fy_mapping(gb, "kind", kind, "id", id,
						 "data", data));
	fyai_diag_check(diag, core->rejected == rejected, err,
			"mcp: the event was rejected");
	*idp = fy_gb_intern_string(gb, id);
	return 0;
err:
	return -1;
}

static void feed_load_cursor(struct fyai_mcp_feed *feed, const char *name)
{
	free(feed->core.cursor);
	feed->core.cursor = fyai_inbox_cursor(feed_ctx(feed),
					      name);
}

static const char *feed_cursor(struct fyai_mcp_feed *feed)
{
	return feed->core.cursor;
}

static const char *feed_kind_cursor(struct fyai_mcp_feed *feed,
				    const char *kind)
{
	return fyai_evcore_cursor_get(&feed->core, kind);
}

static void feed_inherit(struct fyai_mcp_feed *feed, struct fyai_mcp_feed *old)
{
	struct fyai_evcore *core = &feed->core, *from = &old->core;
	unsigned int i;

	free(core->cursor);
	core->cursor = from->cursor;
	from->cursor = NULL;
	core->kcursors = from->kcursors;
	from->kcursors = NULL;
	for (i = 0; i < FYAI_EVCORE_SEEN; i++) {
		core->seen[i] = from->seen[i];
		from->seen[i] = NULL;
	}
	core->seen_next = from->seen_next;
	core->received = from->received;
	core->delivered = from->delivered;
	core->rejected = from->rejected;
	core->resent = from->resent;
	core->dropped = from->dropped;
	core->expired = from->expired;
	core->decided = from->decided;
	free(core->last);
	core->last = from->last;
	from->last = NULL;
}

static void feed_stats(struct fyai_mcp_feed *feed,
		       struct fyai_mcp_feed_stats *stats)
{
	const struct fyai_evcore *core = &feed->core;
	const struct mcp_decision *d;

	*stats = (struct fyai_mcp_feed_stats) {
		.credits = core->credits,
		.received = core->received,
		.delivered = core->delivered,
		.rejected = core->rejected,
		.resent = core->resent,
		.dropped = core->dropped,
		.superseded = core->superseded,
		.paused = core->paused,
		.expired = core->expired,
		.decided = core->decided,
		.last = core->last,
	};
	for (d = feed->decisions; d; d = d->next)
		stats->deciding++;
}

static bool feed_record(struct fyai_mcp_feed *feed, unsigned int i,
			struct fyai_mcp_record *record)
{
	const struct fyai_evrecord *r;

	if (i >= FYAI_EVCORE_RECORDS)
		return false;
	r = &feed->core.records[i];
	record->id = r->id;
	record->kind = r->kind;
	record->data = r->data;
	record->answered = r->answered;
	return true;
}

static void feed_answered(struct fyai_mcp_feed *feed, const char *id)
{
	fyai_evcore_answered(&feed->core, id);
}

const struct fyai_mcp_feed_ops fyai_mcp_feed_fyai = {
	.create = feed_create,
	.destroy = feed_destroy,
	.drop_waiting = feed_drop_waiting,
	.release = feed_release,
	.policy = feed_policy,
	.distrust = feed_distrust,
	.set_window = feed_set_window,
	.window = feed_window,
	.credits = feed_credits,
	.refill = feed_refill,
	.paused = feed_paused,
	.set_per_kind = feed_set_per_kind,
	.set_kinds = feed_set_kinds,
	.kinds = feed_kinds,
	.listed = feed_listed,
	.receive = feed_receive,
	.inject = feed_inject,
	.load_cursor = feed_load_cursor,
	.cursor = feed_cursor,
	.kind_cursor = feed_kind_cursor,
	.inherit = feed_inherit,
	.stats = feed_stats,
	.record = feed_record,
	.answered = feed_answered,
};
