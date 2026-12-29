/*
 * fyai_mcp_events.c - event sources, subscriptions, channels and their routes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/* The most bytes of the name of an event kind. */
#define MCP_EV_KIND_MAX		64
/*
 * The window of in-flight events at fyai. A full window pauses the streams of
 * the server; they start again from the stored cursor when places are free,
 * so no event is lost or rejected for it.
 */
/* Places that must be free before the streams start again. */
#define MCP_EVWIN_RESUME(mcp)	(fymcp_feed(mcp)->window((mcp)->feed) / 2)
#define MCP_EV_HEARTBEAT_MS	30000LL
#define MCP_EV_BACKOFF_FIRST	500u
#define MCP_EV_BACKOFF_MAX	30000u
/* A message on the subscriptions/listen stream of a modern server. */
#define MCP_LISTEN_BACKOFF_MS	500
#define MCP_LISTEN_TRIES	6

static enum fyai_event_action mcp_ev_stream_silent(const struct fyai_event *ev);
static void mcp_ev_stream_start(struct fymcp_ev_stream *st);
static void mcp_ev_poll_start(struct fymcp_ev_stream *st);
static void mcp_channel_drain_later(struct fyai_mcp_ctx *mcp);
static bool mcp_events_relist_submit(struct fyai_mcp_ctx *mcp,
				     const char *cursor);
static char *mcp_strf(const char *fmt, ...)
	__attribute__((format(printf, 1, 2)));

static void mcp_ev_stream_free(struct fymcp_ev_stream *st)
{
	struct fymcp_ev_stream **pp;

	for (pp = &st->mcp->ev_streams; *pp != st; pp = &(*pp)->next)
		;
	*pp = st->next;
	if (st->silence)
		fyai_event_source_remove(st->silence);
	if (st->timer)
		fyai_event_source_remove(st->timer);
	if (st->req)
		fyrpc_request_destroy(st->req);
	free(st->poll_cursor);
	free(st->name);
	free(st);
}

/* The type went: cancel its request; its end frees it. */
static void mcp_ev_stream_remove(struct fymcp_ev_stream *st)
{
	st->removed = true;
	if (st->timer) {
		fyai_event_source_remove(st->timer);
		st->timer = NULL;
	}
	if (!st->req) {
		mcp_ev_stream_free(st);
		return;
	}
	st->end = FYMCP_EVEND_CANCELLED;
	fyrpc_request_cancel(st->req);
}

static void mcp_ev_stream_arm(struct fymcp_ev_stream *st)
{
	struct fyai_event_loop *el =
		fyai_loop_get(fymcp_owner(st->mcp)->loop);

	if (st->silence) {
		fyai_event_source_remove(st->silence);
		st->silence = NULL;
	}
	if (el && !st->poll)
		if (fyai_event_add_timer(el, (int)(3 * st->heartbeat_ms), 0, mcp_ev_stream_silent, st, &st->silence))
			fyai_diag_type(fymcp_owner(st->mcp)->diag, FYAIET_WARNING,
				       "MCP: could not watch an event stream");
}

/* Hand one event of a stream or a poll to the event core. */
static void mcp_ev_deliver(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic cursor = fy_get(params, "cursor", fy_invalid), rec, meta;

	if (!gb)
		return;
	rec = fy_mapping(gb, "kind", fy_get(params, "name", ""),
			 "id", fy_get(params, "eventId", ""),
			 "data", fy_get(params, "data", fy_null));
	if (fy_is_string(cursor))
		rec = fy_assoc(gb, rec, "cursor", cursor);
	if (fy_is_string(fy_get(params, "timestamp", fy_invalid)))
		rec = fy_assoc(gb, rec, "timestamp",
			       fy_get(params, "timestamp"));
	meta = fy_get(params, "_meta", fy_invalid);
	if (fy_is_mapping(meta) && fy_is_valid(fy_get(meta,
			FYMCP_META_DECISION, fy_invalid)))
		rec = fy_assoc(gb, rec, "decision", fy_get(meta,
			FYMCP_META_DECISION));
	fymcp_feed(mcp)->receive(mcp->feed, gb, rec);
}

/* A server that is up and wanted: a stream that ended may start again. */
static bool mcp_ev_stream_wanted(struct fymcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;

	return !fymcp_owner(mcp)->stopping && mcp->ev_window == FYMCP_EVWIN_OPEN &&
	       mcp->conn &&
	       !fyrpc_conn_closed(mcp->conn) && mcp->state == FYMCP_SRV_READY;
}

static enum fyai_event_action mcp_ev_stream_restart(const struct fyai_event *ev)
{
	struct fymcp_ev_stream *st = ev->userdata;

	st->timer = NULL;
	if (mcp_ev_stream_wanted(st)) {
		if (st->poll)
			mcp_ev_poll_start(st);
		else
			mcp_ev_stream_start(st);
	}
	return FYAIEA_CONTINUE;
}

/* Try again after the backoff, which doubles while it fails. */
static void mcp_ev_stream_later(struct fymcp_ev_stream *st, unsigned int ms)
{
	struct fyai_event_loop *el =
		fyai_loop_get(fymcp_owner(st->mcp)->loop);

	if (st->timer) {
		fyai_event_source_remove(st->timer);
		st->timer = NULL;
	}
	if (el && mcp_ev_stream_wanted(st))
		if (fyai_event_add_timer(el, (int)ms, 0, mcp_ev_stream_restart, st, &st->timer))
			fyai_diag_type(fymcp_owner(st->mcp)->diag, FYAIET_WARNING,
				       "MCP: could not start an event stream again");
}

static void mcp_ev_stream_backoff(struct fymcp_ev_stream *st)
{
	unsigned int ms = st->backoff_ms ? st->backoff_ms :
			  MCP_EV_BACKOFF_FIRST;

	st->backoff_ms = ms * 2 > MCP_EV_BACKOFF_MAX ? MCP_EV_BACKOFF_MAX : ms * 2;
	mcp_ev_stream_later(st, ms);
}

/*
 * An attached source that is silent for three heartbeats is gone: tell its
 * owner to close the connection, and detach it.
 */
static void mcp_attach_lost(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	void (*lost)(void *) = mcp->lost;
	void *lost_data = mcp->lost_data;
	char *name;

	if (mcp->removed || mc->stopping || !mcp->conn ||
	    fyrpc_conn_closed(mcp->conn))
		return;
	fyai_diag_type(mc->diag, FYAIET_WARNING,
		       "source '%s' sent nothing for three heartbeats: it is "
		       "detached", mcp->name);
	name = strdup(mcp->name);
	if (!name)
		return;
	/* Notify owner to close the generator's connection. */
	if (lost)
		lost(lost_data);
	fyai_mcp_detach(mc, name);
	free(name);
}

/* No message for three heartbeats: the stream is dead. Start it again. */
static enum fyai_event_action mcp_ev_stream_silent(const struct fyai_event *ev)
{
	struct fymcp_ev_stream *st = ev->userdata;
	struct fyai_mcp *mc = fymcp_owner(st->mcp);

	st->silence = NULL;
	if (st->mcp->attached) {
		mcp_attach_lost(st->mcp);
		return FYAIEA_CONTINUE;
	}
	fyai_diag_type(mc->diag, FYAIET_WARNING,
		       "MCP server '%s': the events of '%s' went silent; "
		       "subscribing again", st->mcp->name, st->name);
	if (st->req) {
		st->end = FYMCP_EVEND_CANCELLED;
		fyrpc_request_cancel(st->req);	/* its end restarts it */
	} else {
		mcp_ev_stream_backoff(st);
	}
	return FYAIEA_CONTINUE;
}

/* A notification on an events/stream request. */
static void mcp_ev_stream_message(struct fyrpc_request *req, fy_generic msg,
				  void *userdata)
{
	struct fymcp_ev_stream *st = userdata;
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	const char *method = fy_get(msg, "method", "");
	fy_generic params = fy_get(msg, "params", fy_map_empty);

	(void)req;
	if (!strcmp(method, "notifications/events/event")) {
		mcp_ev_deliver(mcp, params);
	} else if (!strcmp(method, "notifications/events/active")) {
		st->backoff_ms = 0;
		st->heartbeat_ms = fy_get(params, "heartbeatMs",
					  MCP_EV_HEARTBEAT_MS);
		if (st->heartbeat_ms < 1000)
			st->heartbeat_ms = 1000;
		if (fy_get(params, "truncated", false))
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': events of '%s' were "
				       "lost before the cursor", mcp->name,
				       st->name);
	} else if (!strcmp(method, "notifications/events/error")) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': events of '%s': %s", mcp->name,
			       st->name, fy_get(params, "message", "error"));
	} else if (!strcmp(method, "notifications/events/terminated")) {
		/* The end of the request follows, or we cancel it now. */
		if (st->req) {
			st->end = FYMCP_EVEND_CANCELLED;
			fyrpc_request_cancel(st->req);
		}
		return;
	}
	mcp_ev_stream_arm(st);
}

static void mcp_ev_stream_done(struct fyrpc_request *req, void *userdata)
{
	struct fymcp_ev_stream *st = userdata;

	if (st->removed) {
		mcp_ev_stream_free(st);
		return;
	}
	if (st->end == FYMCP_EVEND_OPEN && !fyrpc_request_ok(req) &&
	    st->report == FYMCP_EVREP_NONE && !fymcp_owner(st->mcp)->stopping) {
		st->report = FYMCP_EVREP_TOLD;
		fyai_diag_type(fymcp_owner(st->mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' refused the stream of its events "
			       "'%s'; it tries again later", st->mcp->name,
			       st->name);
	}
	st->end = FYMCP_EVEND_OPEN;
	fyrpc_request_destroy(req);
	st->req = NULL;
	if (st->silence) {
		fyai_event_source_remove(st->silence);
		st->silence = NULL;
	}
	mcp_ev_stream_backoff(st);
}

/* The window is full: stop the streams; the event at hand comes again. */
bool fyai_mcp_server_full(struct fyai_mcp_ctx *mcp)
{
	struct fymcp_ev_stream *st;

	/* A channel holds its messages itself, before the core sees them. */
	if (!mcp->events_supported || fymcp_channel_active(mcp->channel))
		return false;
	if (mcp->ev_window == FYMCP_EVWIN_OPEN) {
		mcp->ev_window = FYMCP_EVWIN_PAUSED;
		fymcp_feed(mcp)->paused(mcp->feed);
		fyai_diag_tracef(fymcp_owner(mcp)->diag,
				 "event", "the window of '%s' is full: its "
				 "streams pause", mcp->name);
	}
	for (st = mcp->ev_streams; st; st = st->next) {
		if (st->removed)
			continue;
		if (st->timer) {
			fyai_event_source_remove(st->timer);
			st->timer = NULL;
		}
		if (st->req) {
			st->end = FYMCP_EVEND_CANCELLED;
			fyrpc_request_cancel(st->req);
		}
	}
	return true;
}

/* Places came free: start the paused streams again from the stored cursor. */
static void mcp_ev_window_reopen(struct fyai_mcp_ctx *mcp)
{
	struct fymcp_ev_stream *st;

	mcp_channel_drain_later(mcp);
	if (mcp->ev_window != FYMCP_EVWIN_PAUSED ||
	    fymcp_feed(mcp)->credits(mcp->feed) < MCP_EVWIN_RESUME(mcp))
		return;
	mcp->ev_window = FYMCP_EVWIN_OPEN;
	for (st = mcp->ev_streams; st; st = st->next) {
		/* A polled type keeps the cursor of the last answer that was
		 * taken whole: its events need not carry cursors. */
		if (!st->poll) {
			free(st->poll_cursor);
			st->poll_cursor = NULL;
		}
		st->backoff_ms = 0;
		if (!st->removed && !st->req && !st->timer)
			mcp_ev_stream_later(st, 0);
	}
}

static void mcp_ev_stream_start(struct fymcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;
	const char *cur = fymcp_feed(mcp)->kind_cursor(mcp->feed, st->name);

	if (!gb || st->req)
		return;
	params = fy_mapping(gb, "name", st->name, "arguments", fy_map_empty,
			    "cursor", cur ? fy_value(gb, cur) : fy_null,
			    "heartbeatMs", st->heartbeat_ms);
	params = fymcp_request_params(mcp, gb, params);
	st->req = fyrpc_request_submit_stream(mcp->conn, "events/stream",
		params, fyrpc_conn_next_id(mcp->conn),
		mcp_ev_stream_message, mcp_ev_stream_done, st);
	if (!st->req)
		mcp_ev_stream_backoff(st);
	else
		mcp_ev_stream_arm(st);
}

static void mcp_ev_poll_done(struct fyrpc_request *req, void *userdata)
{
	struct fymcp_ev_stream *st = userdata;
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	bool ok = fyrpc_request_ok(req);
	fy_generic result = fyrpc_request_result(req), ev, cursor;
	long long next = 30000;

	if (st->removed) {
		mcp_ev_stream_free(st);
		return;
	}
	if (ok) {
		fy_foreach(ev, fy_get(result, "events", fy_seq_empty))
			mcp_ev_deliver(mcp, ev);
		cursor = fy_get(result, "cursor", fy_invalid);
		/* A full window took only a part: ask for this page again. */
		if (mcp->ev_window == FYMCP_EVWIN_OPEN && fy_is_string(cursor)) {
			free(st->poll_cursor);
			st->poll_cursor = strdup(fy_castp(&cursor, ""));
		}
		if (fy_get(result, "truncated", false))
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': events of '%s' were "
				       "lost before the cursor", mcp->name,
				       st->name);
		next = fy_get(result, "hasMore", false) ? 50 :
		       fy_get(result, "nextPollMs", 5000LL);
		if (next > 50 && next < 1000)
			next = 1000;
		if (next > 300000)
			next = 300000;
	} else {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': polling '%s' failed; trying "
			       "again later", mcp->name, st->name);
	}
	fyrpc_request_destroy(req);
	st->req = NULL;
	mcp_ev_stream_later(st, (unsigned int)next);
}

static void mcp_ev_poll_start(struct fymcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	const char *cur = st->poll_cursor ? st->poll_cursor :
			  fymcp_feed(mcp)->kind_cursor(mcp->feed, st->name);
	unsigned int room;
	fy_generic params;

	if (!gb || st->req)
		return;
	/* Ask only for what fits beside the events in flight. */
	room = fymcp_feed(mcp)->credits(mcp->feed);
	if (!room) {
		mcp_ev_stream_later(st, 1000);
		return;
	}
	params = fy_mapping(gb, "name", st->name, "arguments", fy_map_empty,
			    "cursor", cur ? fy_value(gb, cur) : fy_null,
			    "maxEvents", (long long)room);
	params = fymcp_request_params(mcp, gb, params);
	st->req = fyrpc_request_submit(mcp->conn, "events/poll", params,
		fyrpc_conn_next_id(mcp->conn), false, mcp_ev_poll_done, st);
	if (!st->req)
		mcp_ev_stream_later(st, 30000);
}

/* How to take the events of @kind, which needs no arguments: push, else poll. */
static bool mcp_ev_kind_wanted(struct fy_generic_builder *gb, fy_generic kind,
			       bool *pollp)
{
	fy_generic delivery, item, in;
	bool push, poll = false;

	delivery = fy_get(kind, "delivery", fy_invalid);
	push = !fy_is_sequence(delivery) || !fy_len(delivery);
	if (!push)
		fy_foreach(item, delivery) {
			if (!strcmp(fy_castp(&item, ""), "push"))
				push = true;
			else if (!strcmp(fy_castp(&item, ""), "poll"))
				poll = true;
		}
	in = fy_get(kind, "inputSchema", fy_invalid);
	*pollp = !push;
	return (push || poll) && (fy_is_invalid(in) ||
		fyai_schema_valid(fyai_schema_validate(gb, in, fy_map_empty)));
}

/*
 * Subscribe to each type that is wanted and has no subscription, and end the
 * subscriptions of types that went or changed their delivery.
 */
void fymcp_events_subscribe(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	struct fymcp_ev_stream *st, *next;
	fy_generic key, kind, kinds;
	const char *kname;
	bool poll;
	char *name;

	if (!gb)
		return;
	if (!fymcp_feed(mcp)->cursor(mcp->feed) && mcp->name)
		fymcp_feed(mcp)->load_cursor(mcp->feed, mcp->name);
	kinds = fymcp_kinds(mcp);
	for (st = mcp->ev_streams; st; st = next) {
		next = st->next;
		kind = fy_get(kinds, st->name, fy_invalid);
		if (!st->removed &&
		    (fy_is_invalid(kind) ||
		     !mcp_ev_kind_wanted(gb, kind, &poll) || poll != st->poll))
			mcp_ev_stream_remove(st);
	}
	fy_foreach_key_value(key, kind, kinds) {
		if (!mcp_ev_kind_wanted(gb, kind, &poll))
			continue;
		kname = fy_castp(&key, "");
		for (st = mcp->ev_streams; st; st = st->next)
			if (!st->removed && !strcmp(st->name, kname))
				break;
		if (st)
			continue;
		st = calloc(1, sizeof(*st));
		name = st ? strdup(kname) : NULL;
		if (!name) {
			fyai_diag_type(fymcp_owner(mcp)->diag, FYAIET_ERROR,
				       "MCP server '%s': out of memory for its "
				       "event streams", mcp->name);
			free(st);
			return;
		}
		st->mcp = mcp;
		st->name = name;
		st->poll = poll;
		st->heartbeat_ms = mcp->heartbeat_s > 0 ? mcp->heartbeat_s * 1000 :
				   MCP_EV_HEARTBEAT_MS;
		st->next = mcp->ev_streams;
		mcp->ev_streams = st;
		/* A full window starts it with the others. */
		if (mcp->ev_window != FYMCP_EVWIN_OPEN)
			continue;
		if (st->poll)
			mcp_ev_poll_start(st);
		else
			mcp_ev_stream_start(st);
	}
}

void fymcp_ev_streams_release(struct fyai_mcp_ctx *mcp)
{
	struct fymcp_ev_stream *st;

	while ((st = mcp->ev_streams)) {
		mcp->ev_streams = st->next;
		if (st->silence)
			fyai_event_source_remove(st->silence);
		if (st->timer)
			fyai_event_source_remove(st->timer);
		if (st->req)
			fyrpc_request_destroy(st->req);
		free(st->poll_cursor);
		free(st->name);
		free(st);
	}
}

static void mcp_listen_message(struct fyrpc_request *req, fy_generic msg,
			       void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	const char *method = fy_get(msg, "method", "");

	(void)req;
	mcp->listen_fails = 0;
	if (mcp->listen_lost &&
	    !strcmp(method, "notifications/subscriptions/acknowledged")) {
		mcp->listen_lost = false;
		if (mcp->tools_list_changed)
			fymcp_tools_relist(mcp);
	}
	if (!strcmp(method, "notifications/tools/list_changed"))
		fymcp_tools_relist(mcp);
	else if (!strncmp(method, "notifications/tasks", 19))
		fymcp_task_notified(mcp, fy_get(fy_get(msg, "params",
					fy_map_empty), "taskId", ""));
}

static enum fyai_event_action mcp_listen_retry(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;

	mcp->listen_timer = NULL;
	fymcp_subscribe(mcp);
	return FYAIEA_CONTINUE;
}

/* The server ended the listen, or it failed: listen again, a little later. */
static void mcp_listen_done(struct fyrpc_request *req, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fyai_event_loop *el;

	fyrpc_request_destroy(req);
	mcp->listen_req = NULL;
	if (mc->stopping)
		return;
	mcp->listen_lost = true;
	el = fyai_loop_get(mc->loop);
	if (mcp->listen_fails >= MCP_LISTEN_TRIES || !el ||
	    fyai_event_add_timer(el, MCP_LISTEN_BACKOFF_MS << mcp->listen_fails,
				 0, mcp_listen_retry, mcp, &mcp->listen_timer)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' keeps ending "
			       "subscriptions/listen: its changes are no longer "
			       "followed", mcp->name);
		return;
	}
	mcp->listen_fails++;
}

void fymcp_listen_release(struct fyai_mcp_ctx *mcp)
{
	if (mcp->listen_timer) {
		fyai_event_source_remove(mcp->listen_timer);
		mcp->listen_timer = NULL;
	}
	if (mcp->listen_req) {
		fyrpc_request_destroy(mcp->listen_req);
		mcp->listen_req = NULL;
	}
}

/*
 * A modern server tells its changes on one long request, not on a stream
 * that the client opens: subscriptions/listen with the filters that the
 * server declared.
 */
void fymcp_subscribe(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params, filters = fy_map_empty, tasks;

	if (!gb || mcp->era != FYMCP_ERA_MODERN || mcp->listen_req)
		return;
	tasks = fymcp_task_ids(mcp, gb);
	if (!mcp->tools_list_changed && !fy_len(tasks))
		return;
	if (mcp->tools_list_changed)
		filters = fy_assoc(gb, filters, "toolsListChanged", true);
	/* The tasks that calls wait on tell their status here. */
	if (fy_len(tasks))
		filters = fy_assoc(gb, filters, "taskIds", tasks);
	/* A restart that waits is this one. */
	if (mcp->listen_timer) {
		fyai_event_source_remove(mcp->listen_timer);
		mcp->listen_timer = NULL;
	}
	params = fymcp_request_params(mcp, gb, fy_mapping(gb, "notifications",
							  filters));
	mcp->listen_req = fyrpc_request_submit_stream(mcp->conn,
		"subscriptions/listen", params, fyrpc_conn_next_id(mcp->conn),
		mcp_listen_message, mcp_listen_done, mcp);
}

/* Read `channel` of the server entry. It makes a stdio server a source. */
void fymcp_channel_configure(struct fyai_mcp_ctx *mcp, fy_generic config)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	fy_generic v = fy_get(config, "channel", fy_invalid);

	mcp->channel_config = fy_map_empty;
	if (!fy_is_mapping(v) && !fy_equal(v, true))
		return;
	if (mcp->transport != FYMCP_TRANSPORT_STDIO) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel is a stdio server; "
			       "`channel` has no effect", mcp->name);
		return;
	}
	if (mcp->events_wanted || mcp->proto_mode == FYMCP_PROTO_MODERN)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel speaks the legacy "
			       "protocol, without the Events extension",
			       mcp->name);
	if (fy_is_mapping(v))
		mcp->channel_config = fy_gb_internalize(fymcp_gb(mc), v);
	if (!mcp->channel)
		mcp->channel = fymcp_channel_create();
	if (!mcp->channel) {
		fyai_diag_type(mc->diag, FYAIET_ERROR,
			       "MCP server '%s': cannot create its channel",
			       mcp->name);
		return;
	}
	fymcp_channel_state_set(mcp->channel, FYMCP_CHAN_WANTED);
	mcp->events_wanted = true;
	mcp->proto_mode = FYMCP_PROTO_LEGACY;
	mcp->era = FYMCP_ERA_LEGACY;
}

/* The answer to initialize says whether the server has a channel. */
void fymcp_channel_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	fy_generic exp, kind;
	bool offered;

	exp = fy_get(fy_get(result, "capabilities", fy_map_empty),
		     "experimental", fy_map_empty);
	offered = fy_is_mapping(fy_get(exp, FYMCP_CHANNEL_CAP, fy_invalid));
	if (!fymcp_channel_configured(mcp->channel)) {
		/* One that is offered is shown as not enabled. */
		if (offered && !mcp->channel)
			mcp->channel = fymcp_channel_create();
		fymcp_channel_state_set(mcp->channel, offered ?
					FYMCP_CHAN_OFFERED : FYMCP_CHAN_NONE);
		return;
	}
	fymcp_channel_state_set(mcp->channel, FYMCP_CHAN_WANTED);
	if (!offered) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' is configured as a channel, "
			       "but it declares no claude/channel capability",
			       mcp->name);
		return;
	}
	kind = fymcp_channel_kind(fymcp_arena_gb(mc), mcp->channel_config,
			fy_get(mcp->event_policy, FYMCP_CHANNEL_KIND,
			       fy_invalid));
	fymcp_feed(mcp)->set_kinds(mcp->feed,
			fy_mapping(fymcp_arena_gb(mc), FYMCP_CHANNEL_KIND, kind), true);
	fymcp_feed(mcp)->refill(mcp->feed);
	mcp->events_supported = true;
	fymcp_channel_set_epoch(mcp->channel,
				(long long)time(NULL) * 1000000 + mcp->pid);
	fymcp_channel_state_set(mcp->channel, FYMCP_CHAN_ACTIVE);
}

/* The window has room again: take the messages that wait, oldest first. */
static enum fyai_event_action mcp_channel_drain(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;
	struct fy_generic_builder *gb;
	fy_generic record;

	mcp->channel_drain = NULL;
	gb = fyai_transient_get(fymcp_owner(mcp)->transient);
	while (gb && fymcp_channel_queued(mcp->channel) &&
	       fymcp_feed(mcp)->credits(mcp->feed)) {
		record = fymcp_channel_pop(mcp->channel, gb);
		if (fy_is_valid(record))
			fymcp_feed(mcp)->receive(mcp->feed, gb, record);
		else
			fymcp_channel_lose(mcp->channel);
	}
	return FYAIEA_CONTINUE;
}

/* An acknowledgement runs within a publish: drain from the loop instead. */
static void mcp_channel_drain_later(struct fyai_mcp_ctx *mcp)
{
	struct fyai_event_loop *el;

	if (!fymcp_channel_queued(mcp->channel) ||
	    !fymcp_feed(mcp)->credits(mcp->feed) || mcp->channel_drain)
		return;
	el = fyai_loop_get(fymcp_owner(mcp)->loop);
	if (el)
		if (fyai_event_add_timer(el, 0, 0, mcp_channel_drain, mcp, &mcp->channel_drain))
			fyai_diag_type(fymcp_owner(mcp)->diag, FYAIET_WARNING,
				       "MCP: could not serve the waiting channel messages");
}

static void mcp_channel_close(struct fyai_mcp_ctx *mcp)
{
	if (mcp->channel_drain) {
		fyai_event_source_remove(mcp->channel_drain);
		mcp->channel_drain = NULL;
	}
	fymcp_channel_release(mcp->channel);
}

/* notifications/claude/channel. */
void fymcp_channel_message(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record;
	bool cut;
	int rc;

	/* Not asked for: the server is a tool server, and no more. */
	/* A message of a server with no channel is counted as lost. */
	if (!mcp->channel)
		mcp->channel = fymcp_channel_create();
	if (!gb || !fymcp_channel_active(mcp->channel)) {
		fymcp_channel_lose(mcp->channel);
		return;
	}
	record = fymcp_channel_record(mcp->channel, gb, params, &cut);
	if (fy_is_invalid(record)) {
		fymcp_channel_lose(mcp->channel);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' sent a channel message with no "
			       "text content", mcp->name);
		return;
	}
	if (cut)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel message was cut at "
			       "%d bytes", mcp->name, FYMCP_CHANNEL_CONTENT_MAX);
	/* Those that wait go first. */
	if (!fymcp_channel_queued(mcp->channel) &&
	    fymcp_feed(mcp)->credits(mcp->feed)) {
		fymcp_feed(mcp)->receive(mcp->feed, gb, record);
		return;
	}
	rc = fymcp_channel_push(mcp->channel, gb, record);
	if (rc) {
		fymcp_channel_lose(mcp->channel);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel message was lost: "
			       "%s", mcp->name, rc > 0 ?
			       "too many wait for a turn" :
			       "it could not be kept");
		return;
	}
	mcp_channel_drain_later(mcp);
}

/* The answer to initialize: a legacy server sends no events. */
void fymcp_events_negotiated(struct fyai_mcp_ctx *mcp)
{
	mcp->events_supported = false;
	fymcp_feed(mcp)->set_kinds(mcp->feed, fy_map_empty, false);
	if (mcp->events_wanted && !fymcp_channel_configured(mcp->channel))
		fyai_diag_type(fymcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' is configured for events, but "
			       "it speaks only the legacy protocol; the Events "
			       "extension needs 2026-07-28", mcp->name);
}

/*
 * A type of the Events extension as a kind of the event core: payloadSchema
 * is the schema; the fyai members of _meta (principal, conversation,
 * actions, render, durable, stale, max_age) are the rest of the kind.
 */
static fy_generic mcp_event_type_kind(struct fyai_mcp *mc, fy_generic type,
				      fy_generic policy)
{
	fy_generic kind, extra, key, value, mine;
	fy_generic gname = fy_get(type, "name", fy_invalid);
	fy_generic schema = fy_get(type, "payloadSchema", fy_invalid);

	kind = fy_mapping(fymcp_arena_gb(mc), "name", fy_get(type, "name", ""),
			  "schema", fy_is_valid(schema) ? schema : fy_value(fymcp_arena_gb(mc), true),
			  "delivery", fy_get(type, "delivery", fy_seq_empty),
			  "inputSchema", fy_get(type, "inputSchema",
					    fy_value(fymcp_arena_gb(mc), true)));
	extra = fy_get(fy_get(type, "_meta", fy_map_empty),
		       FYMCP_META_KIND, fy_invalid);
	if (fy_is_mapping(extra))
		fy_foreach_key_value(key, value, extra)
			kind = fy_assoc(fymcp_arena_gb(mc), kind, key, value);
	/* What the user set for the kind wins over what the server hints. */
	mine = fy_is_string(gname) ? fy_get(policy, fy_castp(&gname, ""),
					    fy_invalid) : fy_invalid;
	if (fy_is_mapping(mine))
		fy_foreach_key_value(key, value, mine)
			kind = fy_assoc(fymcp_arena_gb(mc), kind, key, value);
	return kind;
}

fy_generic fymcp_events_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic kinds, fy_generic result)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	fy_generic list, kind, schema, gname;
	const char *name;

	list = fy_get(result, "events", fy_seq_empty);
	fy_foreach(kind, list) {
		/* A short string lives in its generic: keep it in scope. */
		gname = fy_get(kind, "name", fy_invalid);
		name = fy_is_string(gname) ? fy_castp(&gname, "") : "";
		kind = mcp_event_type_kind(mc, kind, mcp->event_policy);
		schema = fy_get(kind, "schema", fy_invalid);
		if (!fyai_word_valid(name, MCP_EV_KIND_MAX,
					    "-_.") ||
		    !(fy_is_mapping(schema) || fy_is_bool(schema))) {
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s' lists an event kind "
				       "'%.64s' without a valid name or schema; "
				       "it is ignored", mcp->name, name);
			continue;
		}
		kinds = fy_assoc(fymcp_arena_gb(mc), kinds, name, kind);
	}
	return kinds;
}

static void mcp_events_relist_done(struct fyrpc_request *req,
				   void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = fymcp_owner(mcp);
	fy_generic result = fyrpc_request_result(req);
	bool ok = fyrpc_request_ok(req), more = false;
	char *cursor = NULL;

	if (ok) {
		mcp->event_relist_kinds = fymcp_events_collect(mcp,
			mcp->event_relist_kinds, result);
		cursor = strdup(fy_get(result, "nextCursor", ""));
		ok = cursor != NULL;
	}
	fyrpc_request_destroy(req);
	mcp->event_relist = NULL;
	if (ok && *cursor) {
		more = mcp_events_relist_submit(mcp, cursor);
		ok = more;
	}
	free(cursor);
	if (more)
		return;
	if (ok) {
		fymcp_feed(mcp)->set_kinds(mcp->feed, mcp->event_relist_kinds,
					   true);
		/* The actions and the subscriptions follow the kinds. */
		fymcp_actions_apply(mcp);
		fymcp_events_subscribe(mcp);
		fyai_mcp_publish_tools(mc);
	} else
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its event kinds, but "
			       "they could not be listed; the old ones stay",
			       mcp->name);
	mcp->event_relist_kinds = fy_invalid;
	if (mcp->events_dirty)
		fymcp_events_relist(mcp);
}

static bool mcp_events_relist_submit(struct fyai_mcp_ctx *mcp,
				     const char *cursor)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;

	if (!gb)
		return false;
	params = cursor ? fy_mapping(gb, "cursor", cursor) : fy_map_empty;
	params = fymcp_request_params(mcp, gb, params);
	mcp->event_relist = fyrpc_request_submit(mcp->conn,
		"events/list", params, fyrpc_conn_next_id(mcp->conn),
		false, mcp_events_relist_done, mcp);
	return mcp->event_relist != NULL;
}

/* The server changed its kinds: list them again, from the first page. */
void fymcp_events_relist(struct fyai_mcp_ctx *mcp)
{
	if (!fymcp_feed(mcp)->listed(mcp->feed))
		return;
	/* The pages in flight can be of the list before this change. */
	mcp->events_dirty = mcp->event_relist != NULL;
	if (mcp->event_relist)
		return;
	mcp->event_relist_kinds = fy_map_empty;
	if (!mcp_events_relist_submit(mcp, NULL))
		fyai_diag_type(fymcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its event kinds, but "
			       "they could not be listed; the old ones stay",
			       mcp->name);
}

/*
 * Release connection-scoped event state. When @keep is true (attached source
 * entering its grace period), preserve the cursor, seen IDs, and counters.
 */
void fymcp_events_release_keep(struct fyai_mcp_ctx *mcp, bool keep)
{
	if (mcp->event_relist) {
		fyrpc_request_destroy(mcp->event_relist);
		mcp->event_relist = NULL;
	}
	if (mcp->tools_relist) {
		fyrpc_request_destroy(mcp->tools_relist);
		mcp->tools_relist = NULL;
	}
	fymcp_listen_release(mcp);
	fymcp_ev_streams_release(mcp);
	mcp_channel_close(mcp);
	/* An event that waits for its decision is sent again next time. */
	if (mcp->feed) {
		fymcp_feed(mcp)->drop_waiting(mcp->feed);
		if (!keep)
			fymcp_feed(mcp)->release(mcp->feed);
	}
}

void fymcp_events_release(struct fyai_mcp_ctx *mcp)
{
	fymcp_events_release_keep(mcp, false);
}













/*
 * Bound actions. A kind names tools of its server that answer an event of
 * the kind, and binds arguments of each to JSON Pointers into the data of
 * the event: {"reply": {"bind": {"channel": "/channel", "thread_ts": "/ts"}}}.
 * fyai offers such a tool without the bound arguments and with one more,
 * `event`, the id of the event it answers. A call fills the bound arguments
 * from the event, so the model cannot answer into the wrong place.
 */

/* The bind of @tool in @kind, or fy_invalid when the kind does not bind it. */
static fy_generic mcp_action_bind(fy_generic kind, const char *tool)
{
	fy_generic bind = fy_get(fy_get(fy_get(kind, "actions", fy_invalid),
					tool, fy_invalid), "bind", fy_invalid);

	return fy_is_mapping(bind) ? bind : fy_invalid;
}

/* Whether a kind of @mcp binds @tool. */
bool fymcp_action_bound(struct fyai_mcp_ctx *mcp, const char *tool)
{
	fy_generic name, kind, kinds = fymcp_kinds(mcp);

	if (!fymcp_feed(mcp)->listed(mcp->feed) || !fy_is_mapping(kinds))
		return false;
	fy_foreach_key_value(name, kind, kinds)
		if (fy_is_valid(mcp_action_bind(kind, tool)))
			return true;
	return false;
}


/*
 * Offer the actions: each tool that a kind binds loses the arguments that
 * any kind binds, and takes `event`. Rebuilt from the tools as listed.
 */
void fymcp_actions_apply(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);
	struct fy_generic_builder *gb = fymcp_arena_gb(mc);
	fy_generic tool, schema, props, required, kname, kind, bind, arg, ptr;
	fy_generic out = fy_seq_empty, kept, item, dflt, fn, entry, actions;
	fy_generic gname, gdesc, full, all = fymcp_kinds(mcp);
	const char *name, *desc, *kinds;
	bool bound;

	if (!fy_is_sequence(mcp->tools_raw) || !fy_is_mapping(all))
		return;
	fy_foreach_key_value(kname, kind, all) {
		actions = fy_get(kind, "actions", fy_invalid);
		if (fy_is_invalid(actions))
			continue;
		fy_foreach_key_value(arg, bind, actions) {
			bound = false;
			fy_foreach(tool, mcp->tools_raw)
				if (fy_equal(fy_get(tool, "name", fy_invalid), arg))
					bound = true;
			if (!bound)
				fyai_diag_type(mc->diag, FYAIET_WARNING,
					"MCP server '%s': kind '%s' binds the "
					"tool '%s', which it does not have",
					mcp->name, fy_castp(&kname, "?"),
					fy_castp(&arg, "?"));
			fy_foreach_key_value(arg, ptr,
				fy_get(bind, "bind", fy_map_empty))
				if (!fy_is_string(ptr) ||
				    (*fy_castp(&ptr, "") &&
				     *fy_castp(&ptr, "") != '/'))
					fyai_diag_type(mc->diag, FYAIET_WARNING,
						"MCP server '%s': kind '%s' binds "
						"'%s' to a value that is not a "
						"JSON Pointer", mcp->name,
						fy_castp(&kname, "?"),
						fy_castp(&arg, "?"));
		}
	}
	fy_foreach(tool, mcp->tools_raw) {
		/* A short string lives in its generic: keep both in scope. */
		gname = fy_get(tool, "name", fy_invalid);
		gdesc = fy_get(tool, "description", fy_invalid);
		name = fy_is_string(gname) ? fy_castp(&gname, "") : "";
		desc = fy_is_string(gdesc) ? fy_castp(&gdesc, "") : "";
		dflt = fy_mapping("type", "object");
		schema = fy_get(tool, "inputSchema", dflt);
		kinds = NULL;
		if (*name && fymcp_action_bound(mcp, name) && fy_is_mapping(schema)) {
			props = fy_get(schema, "properties", fy_map_empty);
			required = fy_get(schema, "required", fy_seq_empty);
			fy_foreach_key_value(kname, kind, all) {
				bind = mcp_action_bind(kind, name);
				if (fy_is_invalid(bind))
					continue;
				kinds = kinds ? fy_sprintfa("%s, %s", kinds,
						fy_castp(&kname, "")) :
					fy_castp(&kname, "");
				fy_foreach_key_value(arg, ptr, bind) {
					kept = fy_map_empty;
					fy_foreach_key_value(item, dflt, props)
						if (!fy_equal(item, arg))
							kept = fy_assoc(gb, kept,
								item, dflt);
					props = kept;
					kept = fy_seq_empty;
					fy_foreach(item, required)
						if (!fy_equal(item, arg))
							kept = fy_append(gb, kept,
									 item);
					required = kept;
				}
			}
			props = fy_assoc(gb, props, "event", fy_mapping(gb,
				"type", "string",
				"description", "The id of the event that this "
				"answers, as its card gives it. Omit it when "
				"one event of the kind is open."));
			schema = fy_assoc(gb, schema, "properties", props);
			schema = fy_len(required) ?
				 fy_assoc(gb, schema, "required", required) :
				 fy_assoc(gb, schema, "required", fy_seq_empty);
		}
		full = kinds ? fy_stringf(gb,
			"%s\n\nIt answers an event of %s: the event fills "
			"the arguments that say where.", desc, kinds) :
			fy_value(gb, desc);
		/* The instructions stay with the first tool, as listed. */
		if (mcp->instructions && !fy_len(out))
			full = fy_stringf(gb, "%s\n\n%s", fy_castp(&full, ""),
					  mcp->instructions);
		fn = fy_mapping(gb,
			"name", fy_sprintfa(FYMCP_PREFIX "%s__%s", mcp->name, name),
			"description", full,
			"parameters", schema);
		entry = fy_mapping(gb, "type", "function", "function", fn);
		out = fy_append(gb, out, entry);
	}
	mcp->tools = out;
}


/* How to answer the event: its actions, the names the model calls. */
void fyai_mcp_server_answer_line(struct fyai_mcp_ctx *mcp, FILE *mf,
				 const char *kind, const char *id)
{
	fy_generic actions = fy_get(fy_get(fymcp_kinds(mcp), kind, fy_invalid),
				    "actions", fy_invalid), tool, v;
	const char *sep = "";

	if (!fy_is_mapping(actions) || !fy_len(actions))
		return;
	fprintf(mf, "\nAnswer with ");
	fy_foreach_key_value(tool, v, actions) {
		fprintf(mf, "%s" FYMCP_PREFIX "%s__%s", sep, mcp->name,
			fy_castp(&tool, ""));
		sep = ", ";
	}
	fprintf(mf, " and event \"%s\"; the event fills where it goes.", id);
}

/* A text in its own allocation, or NULL. */
static char *mcp_strf(const char *fmt, ...)
{
	va_list ap;
	char *s;
	int rc;

	va_start(ap, fmt);
	rc = vasprintf(&s, fmt, ap);
	va_end(ap);
	return rc < 0 ? NULL : s;
}

/*
 * The arguments of a call of the action @tool: the arguments of the model,
 * without `event`, with the bound ones from the event. The event is the one
 * named, else the only open one of a kind that binds the tool. fy_invalid
 * with the reason in @whyp, allocated, when there is none; the id of the
 * event in @idp.
 */
fy_generic fymcp_action_args(struct fyai_mcp_ctx *mcp,
				  struct fy_generic_builder *gb,
				  const char *tool, fy_generic args,
				  const char **idp, char **whyp)
{
	struct fyai_mcp_record r, found = { 0 };
	fy_generic kinds = fymcp_kinds(mcp);
	fy_generic named = fy_get(args, "event", fy_invalid), bind, data, v;
	fy_generic key, ptr, out = fy_map_empty;
	const char *open = NULL;
	unsigned int i, count = 0;

	for (i = 0; fymcp_feed(mcp)->record(mcp->feed, i, &r); i++) {
		if (!r.id || fy_is_invalid(mcp_action_bind(fy_get(kinds,
				r.kind, fy_invalid), tool)))
			continue;
		if (fy_is_string(named)) {
			if (!strcmp(r.id, fy_castp(&named, "")))
				found = r;
			continue;
		}
		if (r.answered)
			continue;
		found = r;
		count++;
		open = open ? fy_sprintfa("%s, %s", open, r.id) : r.id;
	}
	if (fy_is_string(named) && !found.id) {
		*whyp = mcp_strf("tool error: no event '%s' of %s that "
				 "%s answers is known", fy_castp(&named, ""),
				 mcp->name, tool);
		return fy_invalid;
	}
	if (!fy_is_string(named) && count != 1) {
		*whyp = count ? mcp_strf("tool error: name the event that "
				"this answers: %s are open", open) :
			mcp_strf("tool error: no event that %s answers is "
				 "open; name one with event", tool);
		return fy_invalid;
	}
	data = fyut_parse_json_string(gb, found.data);
	bind = mcp_action_bind(fy_get(kinds, found.kind, fy_invalid), tool);
	fy_foreach_key_value(key, v, args)
		if (!fy_equal(key, "event"))
			out = fy_assoc(gb, out, key, v);
	fy_foreach_key_value(key, ptr, bind) {
		v = fy_is_string(ptr) ?
		    fyai_json_pointer(data, fy_castp(&ptr, "")) : fy_invalid;
		if (fy_is_invalid(v)) {
			*whyp = mcp_strf("tool error: the event '%s' has no "
					 "value for %s", found.id,
					 fy_castp(&key, "?"));
			return fy_invalid;
		}
		out = fy_assoc(gb, out, key, v);
	}
	*idp = found.id;
	return out;
}

/* An action answered its event: it is no longer open. */
void fymcp_event_answered(struct fyai_mcp *mc, const char *server,
			       const char *id)
{
	struct fyai_mcp_ctx *mcp = fymcp_find_server(mc, server);

	if (mcp)
		fymcp_feed(mcp)->answered(mcp->feed, id);
}

/* What the host asks of a server, for its feed. */

const char *fyai_mcp_server_name(const struct fyai_mcp_ctx *mcp)
{
	return mcp->name;
}

struct fyai_mcp_feed *fyai_mcp_server_feed(struct fyai_mcp *mc,
					   const char *name)
{
	struct fyai_mcp_ctx *mcp = fymcp_find_server(mc, name);

	/* Late acknowledgements still apply during the detached grace period. */
	if (!mcp)
		mcp = fymcp_find_detached(mc, name);
	if (mcp && mcp->detached)
		return mcp->feed;
	if (!mcp || !mcp->events_supported || !mcp->conn ||
	    fyrpc_conn_closed(mcp->conn))
		return NULL;
	return mcp->feed;
}

bool fyai_mcp_server_connected(const struct fyai_mcp_ctx *mcp)
{
	return mcp->conn && !fyrpc_conn_closed(mcp->conn);
}

/*
 * Tell a source that has the delivery extension what became of an event.
 * Others are told nothing; the cursor is the authority.
 */
void fyai_mcp_server_outcome(struct fyai_mcp_ctx *mcp,
			     struct fy_generic_builder *gb, const char *id,
			     const char *outcome, const char *cursor,
			     const char *branch, const char *reason)
{
	fy_generic params;

	if (!mcp->delivery || mcp->detached || !mcp->conn || !id)
		return;
	params = fy_mapping(gb, "eventId", id, "outcome", outcome);
	if (cursor)
		params = fy_assoc(gb, params, "cursor", cursor);
	if (branch)
		params = fy_assoc(gb, params, "branch", branch);
	if (reason)
		params = fy_assoc(gb, params, "reason", reason);
	(void)fyrpc_notify(mcp->conn, FYMCP_NOTIFY_OUTCOME, params);
}

void fyai_mcp_server_rejected(struct fyai_mcp_ctx *mcp,
			      struct fy_generic_builder *gb, const char *id,
			      fy_generic problems)
{
	if (!mcp->delivery || mcp->detached || !id)
		return;
	(void)fyrpc_notify(mcp->conn, FYMCP_NOTIFY_OUTCOME, fy_mapping(gb,
		"eventId", id, "outcome", "rejected", "problems", problems));
}

void fyai_mcp_server_room(struct fyai_mcp_ctx *mcp)
{
	mcp_ev_window_reopen(mcp);
}

void fyai_mcp_server_changed(struct fyai_mcp *mc)
{
	fymcp_sources_publish(mc);
}

char *fyai_mcp_server_action_tool(struct fyai_mcp_ctx *mcp, const char *kind,
				  const char *action)
{
	if (fy_is_invalid(mcp_action_bind(fy_get(fymcp_kinds(mcp), kind,
						 fy_invalid), action)))
		return NULL;
	return mcp_strf(FYMCP_PREFIX "%s__%s", mcp->name, action);
}
