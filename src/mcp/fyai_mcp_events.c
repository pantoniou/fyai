/*
 * fyai_mcp_events.c - event sources, subscriptions, channels and their routes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/* How long a decision of a route may take, by default, in seconds. */
#define MCP_DECIDE_TIMEOUT	120
/* The longest that a deferred event waits, in seconds. */
#define MCP_DEFER_MAX		(24 * 3600)
/*
 * The window of in-flight events at fyai. A full window pauses the streams of
 * the server; they start again from the stored cursor when places are free,
 * so no event is lost or rejected for it.
 */
/* Places that must be free before the streams start again. */
#define MCP_EVWIN_RESUME(mcp)	(fyai_evcore_window(&(mcp)->ev) / 2)
#define MCP_EV_HEARTBEAT_MS	30000LL
#define MCP_EV_BACKOFF_FIRST	500u
#define MCP_EV_BACKOFF_MAX	30000u
/* A message on the subscriptions/listen stream of a modern server. */
#define MCP_LISTEN_BACKOFF_MS	500
#define MCP_LISTEN_TRIES	6

static enum fyai_event_action mcp_ev_stream_silent(const struct fyai_event *ev);
static void mcp_ev_stream_start(struct mcp_ev_stream *st);
static void mcp_ev_poll_start(struct mcp_ev_stream *st);
static void mcp_channel_drain_later(struct fyai_mcp_ctx *mcp);
static bool mcp_events_relist_submit(struct fyai_mcp_ctx *mcp,
				     const char *cursor);
static char *mcp_strf(const char *fmt, ...)
	__attribute__((format(printf, 1, 2)));

static void mcp_ev_stream_free(struct mcp_ev_stream *st)
{
	struct mcp_ev_stream **pp;

	for (pp = &st->mcp->ev_streams; *pp != st; pp = &(*pp)->next)
		;
	*pp = st->next;
	if (st->silence)
		fyai_event_source_remove(st->silence);
	if (st->timer)
		fyai_event_source_remove(st->timer);
	if (st->req)
		jsonrpc_request_destroy(st->req);
	free(st->poll_cursor);
	free(st->name);
	free(st);
}

/* The type went: cancel its request; its end frees it. */
static void mcp_ev_stream_remove(struct mcp_ev_stream *st)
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
	st->end = MCP_EVEND_CANCELLED;
	jsonrpc_request_cancel(st->req);
}

static void mcp_ev_stream_arm(struct mcp_ev_stream *st)
{
	struct fyai_event_loop *el =
		fyai_loop_get(mcp_owner(st->mcp)->loop);

	if (st->silence) {
		fyai_event_source_remove(st->silence);
		st->silence = NULL;
	}
	if (el && !st->poll)
		if (fyai_event_add_timer(el, (int)(3 * st->heartbeat_ms), 0, mcp_ev_stream_silent, st, &st->silence))
			fyai_diag_type(mcp_owner(st->mcp)->diag, FYAIET_WARNING,
				       "MCP: could not watch an event stream");
}

/* Hand one event of a stream or a poll to the event core. */
static void mcp_ev_deliver(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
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
			MCP_META_DECISION, fy_invalid)))
		rec = fy_assoc(gb, rec, "decision", fy_get(meta,
			MCP_META_DECISION));
	fyai_evcore_receive(&mcp->ev, gb, rec);
}

/* A server that is up and wanted: a stream that ended may start again. */
static bool mcp_ev_stream_wanted(struct mcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;

	return !mcp_owner(mcp)->stopping && mcp->ev_window == MCP_EVWIN_OPEN &&
	       mcp->conn &&
	       !jsonrpc_conn_closed(mcp->conn) && mcp->state == MCP_SRV_READY;
}

static enum fyai_event_action mcp_ev_stream_restart(const struct fyai_event *ev)
{
	struct mcp_ev_stream *st = ev->userdata;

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
static void mcp_ev_stream_later(struct mcp_ev_stream *st, unsigned int ms)
{
	struct fyai_event_loop *el =
		fyai_loop_get(mcp_owner(st->mcp)->loop);

	if (st->timer) {
		fyai_event_source_remove(st->timer);
		st->timer = NULL;
	}
	if (el && mcp_ev_stream_wanted(st))
		if (fyai_event_add_timer(el, (int)ms, 0, mcp_ev_stream_restart, st, &st->timer))
			fyai_diag_type(mcp_owner(st->mcp)->diag, FYAIET_WARNING,
				       "MCP: could not start an event stream again");
}

static void mcp_ev_stream_backoff(struct mcp_ev_stream *st)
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
	struct fyai_mcp *mc = mcp_owner(mcp);
	void (*lost)(void *) = mcp->lost;
	void *lost_data = mcp->lost_data;
	char *name;

	if (mcp->removed || mc->stopping || !mcp->conn ||
	    jsonrpc_conn_closed(mcp->conn))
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
	struct mcp_ev_stream *st = ev->userdata;
	struct fyai_mcp *mc = mcp_owner(st->mcp);

	st->silence = NULL;
	if (st->mcp->attached) {
		mcp_attach_lost(st->mcp);
		return FYAIEA_CONTINUE;
	}
	fyai_diag_type(mc->diag, FYAIET_WARNING,
		       "MCP server '%s': the events of '%s' went silent; "
		       "subscribing again", st->mcp->name, st->name);
	if (st->req) {
		st->end = MCP_EVEND_CANCELLED;
		jsonrpc_request_cancel(st->req);	/* its end restarts it */
	} else {
		mcp_ev_stream_backoff(st);
	}
	return FYAIEA_CONTINUE;
}

/* A notification on an events/stream request. */
static void mcp_ev_stream_message(struct jsonrpc_request *req, fy_generic msg,
				  void *userdata)
{
	struct mcp_ev_stream *st = userdata;
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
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
			st->end = MCP_EVEND_CANCELLED;
			jsonrpc_request_cancel(st->req);
		}
		return;
	}
	mcp_ev_stream_arm(st);
}

static void mcp_ev_stream_done(struct jsonrpc_request *req, void *userdata)
{
	struct mcp_ev_stream *st = userdata;

	if (st->removed) {
		mcp_ev_stream_free(st);
		return;
	}
	if (st->end == MCP_EVEND_OPEN && !jsonrpc_request_ok(req) &&
	    st->report == MCP_EVREP_NONE && !mcp_owner(st->mcp)->stopping) {
		st->report = MCP_EVREP_TOLD;
		fyai_diag_type(mcp_owner(st->mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' refused the stream of its events "
			       "'%s'; it tries again later", st->mcp->name,
			       st->name);
	}
	st->end = MCP_EVEND_OPEN;
	jsonrpc_request_destroy(req);
	st->req = NULL;
	if (st->silence) {
		fyai_event_source_remove(st->silence);
		st->silence = NULL;
	}
	mcp_ev_stream_backoff(st);
}

/* The window is full: stop the streams; the event at hand comes again. */
static bool mcp_ev_window_full(struct fyai_evcore *core)
{
	struct fyai_mcp_ctx *mcp = container_of(core, struct fyai_mcp_ctx, ev);
	struct mcp_ev_stream *st;

	/* A channel holds its messages itself, before the core sees them. */
	if (!mcp->events_supported || mcp_channel_active(mcp->channel))
		return false;
	if (mcp->ev_window == MCP_EVWIN_OPEN) {
		mcp->ev_window = MCP_EVWIN_PAUSED;
		mcp->ev.paused++;
		fyai_diag_tracef("event", "the window of '%s' is full: its "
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
			st->end = MCP_EVEND_CANCELLED;
			jsonrpc_request_cancel(st->req);
		}
	}
	return true;
}

/* Places came free: start the paused streams again from the stored cursor. */
static void mcp_ev_window_reopen(struct fyai_mcp_ctx *mcp)
{
	struct mcp_ev_stream *st;

	mcp_channel_drain_later(mcp);
	if (mcp->ev_window != MCP_EVWIN_PAUSED ||
	    mcp->ev.credits < MCP_EVWIN_RESUME(mcp))
		return;
	mcp->ev_window = MCP_EVWIN_OPEN;
	for (st = mcp->ev_streams; st; st = st->next) {
		free(st->poll_cursor);
		st->poll_cursor = NULL;
		st->backoff_ms = 0;
		if (!st->removed && !st->req && !st->timer)
			mcp_ev_stream_later(st, 0);
	}
}

static void mcp_ev_stream_start(struct mcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;
	const char *cur = fyai_evcore_cursor_get(&mcp->ev, st->name);

	if (!gb || st->req)
		return;
	params = fy_mapping(gb, "name", st->name, "arguments", fy_map_empty,
			    "cursor", cur ? fy_value(gb, cur) : fy_null,
			    "heartbeatMs", st->heartbeat_ms);
	params = mcp_request_params(mcp, gb, params);
	st->req = jsonrpc_request_submit_stream(mcp->conn, "events/stream",
		params, jsonrpc_conn_next_id(mcp->conn),
		mcp_ev_stream_message, mcp_ev_stream_done, st);
	if (!st->req)
		mcp_ev_stream_backoff(st);
	else
		mcp_ev_stream_arm(st);
}

static void mcp_ev_poll_done(struct jsonrpc_request *req, void *userdata)
{
	struct mcp_ev_stream *st = userdata;
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	bool ok = jsonrpc_request_ok(req);
	fy_generic result = jsonrpc_request_result(req), ev, cursor;
	long long next = 30000;

	if (st->removed) {
		mcp_ev_stream_free(st);
		return;
	}
	if (ok) {
		fy_foreach(ev, fy_get(result, "events", fy_seq_empty))
			mcp_ev_deliver(mcp, ev);
		cursor = fy_get(result, "cursor", fy_invalid);
		if (fy_is_string(cursor)) {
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
	jsonrpc_request_destroy(req);
	st->req = NULL;
	mcp_ev_stream_later(st, (unsigned int)next);
}

static void mcp_ev_poll_start(struct mcp_ev_stream *st)
{
	struct fyai_mcp_ctx *mcp = st->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	const char *cur = st->poll_cursor ? st->poll_cursor :
			  fyai_evcore_cursor_get(&mcp->ev, st->name);
	fy_generic params;

	if (!gb || st->req)
		return;
	params = fy_mapping(gb, "name", st->name, "arguments", fy_map_empty,
			    "cursor", cur ? fy_value(gb, cur) : fy_null,
			    "maxEvents", (long long)fyai_evcore_window(&mcp->ev));
	params = mcp_request_params(mcp, gb, params);
	st->req = jsonrpc_request_submit(mcp->conn, "events/poll", params,
		jsonrpc_conn_next_id(mcp->conn), false, mcp_ev_poll_done, st);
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
void mcp_events_subscribe(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	struct mcp_ev_stream *st, *next;
	fy_generic key, kind;
	const char *kname;
	bool poll;
	char *name;

	if (!gb)
		return;
	if (!mcp->ev.cursor && mcp->name)
		mcp->ev.cursor = fyai_inbox_cursor(
			fyai_mcp_state_ctx(mc), mcp->name);
	for (st = mcp->ev_streams; st; st = next) {
		next = st->next;
		kind = fy_get(mcp->ev.kinds, st->name, fy_invalid);
		if (!st->removed &&
		    (fy_is_invalid(kind) ||
		     !mcp_ev_kind_wanted(gb, kind, &poll) || poll != st->poll))
			mcp_ev_stream_remove(st);
	}
	fy_foreach_key_value(key, kind, mcp->ev.kinds) {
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
			fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_ERROR,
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
		if (mcp->ev_window != MCP_EVWIN_OPEN)
			continue;
		if (st->poll)
			mcp_ev_poll_start(st);
		else
			mcp_ev_stream_start(st);
	}
}

void mcp_ev_streams_release(struct fyai_mcp_ctx *mcp)
{
	struct mcp_ev_stream *st;

	while ((st = mcp->ev_streams)) {
		mcp->ev_streams = st->next;
		if (st->silence)
			fyai_event_source_remove(st->silence);
		if (st->timer)
			fyai_event_source_remove(st->timer);
		if (st->req)
			jsonrpc_request_destroy(st->req);
		free(st->poll_cursor);
		free(st->name);
		free(st);
	}
}

static void mcp_listen_message(struct jsonrpc_request *req, fy_generic msg,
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
			mcp_tools_relist(mcp);
	}
	if (!strcmp(method, "notifications/tools/list_changed"))
		mcp_tools_relist(mcp);
	else if (!strncmp(method, "notifications/tasks", 19))
		mcp_task_notified(mcp, fy_get(fy_get(msg, "params",
					fy_map_empty), "taskId", ""));
}

static enum fyai_event_action mcp_listen_retry(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;

	mcp->listen_timer = NULL;
	mcp_subscribe(mcp);
	return FYAIEA_CONTINUE;
}

/* The server ended the listen, or it failed: listen again, a little later. */
static void mcp_listen_done(struct jsonrpc_request *req, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_event_loop *el;

	jsonrpc_request_destroy(req);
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

void mcp_listen_release(struct fyai_mcp_ctx *mcp)
{
	if (mcp->listen_timer) {
		fyai_event_source_remove(mcp->listen_timer);
		mcp->listen_timer = NULL;
	}
	if (mcp->listen_req) {
		jsonrpc_request_destroy(mcp->listen_req);
		mcp->listen_req = NULL;
	}
}

/*
 * A modern server tells its changes on one long request, not on a stream
 * that the client opens: subscriptions/listen with the filters that the
 * server declared.
 */
void mcp_subscribe(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params, filters = fy_map_empty, tasks;

	if (!gb || mcp->era != MCP_ERA_MODERN || mcp->listen_req)
		return;
	tasks = mcp_task_ids(mcp, gb);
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
	params = mcp_request_params(mcp, gb, fy_mapping(gb, "notifications",
							filters));
	mcp->listen_req = jsonrpc_request_submit_stream(mcp->conn,
		"subscriptions/listen", params, jsonrpc_conn_next_id(mcp->conn),
		mcp_listen_message, mcp_listen_done, mcp);
}

/* Read `channel` of the server entry. It makes a stdio server a source. */
void mcp_channel_configure(struct fyai_mcp_ctx *mcp, fy_generic config)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic v = fy_get(config, "channel", fy_invalid);

	mcp->channel_config = fy_map_empty;
	if (!fy_is_mapping(v) && !fy_equal(v, true))
		return;
	if (mcp->transport != MCP_TRANSPORT_STDIO) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel is a stdio server; "
			       "`channel` has no effect", mcp->name);
		return;
	}
	if (mcp->events_wanted || mcp->proto_mode == MCP_PROTO_MODERN)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel speaks the legacy "
			       "protocol, without the Events extension",
			       mcp->name);
	if (fy_is_mapping(v))
		mcp->channel_config = fy_gb_internalize(mc->cfg->gb, v);
	if (!mcp->channel)
		mcp->channel = mcp_channel_create();
	if (!mcp->channel) {
		fyai_diag_type(mc->diag, FYAIET_ERROR,
			       "MCP server '%s': cannot create its channel",
			       mcp->name);
		return;
	}
	mcp_channel_state_set(mcp->channel, MCP_CHAN_WANTED);
	mcp->events_wanted = true;
	mcp->proto_mode = MCP_PROTO_LEGACY;
	mcp->era = MCP_ERA_LEGACY;
}

/* The answer to initialize says whether the server has a channel. */
void mcp_channel_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic exp, kind;
	bool offered;

	exp = fy_get(fy_get(result, "capabilities", fy_map_empty),
		     "experimental", fy_map_empty);
	offered = fy_is_mapping(fy_get(exp, MCP_CHANNEL_CAP, fy_invalid));
	if (!mcp_channel_configured(mcp->channel)) {
		/* One that is offered is shown as not enabled. */
		if (offered && !mcp->channel)
			mcp->channel = mcp_channel_create();
		mcp_channel_state_set(mcp->channel, offered ?
				      MCP_CHAN_OFFERED : MCP_CHAN_NONE);
		return;
	}
	mcp_channel_state_set(mcp->channel, MCP_CHAN_WANTED);
	if (!offered) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' is configured as a channel, "
			       "but it declares no claude/channel capability",
			       mcp->name);
		return;
	}
	kind = mcp_channel_kind(mc->arena->gb, mcp->channel_config,
			fy_get(mcp->event_policy, MCP_CHANNEL_KIND,
			       fy_invalid));
	mcp->ev.kinds = fy_mapping(mc->arena->gb, MCP_CHANNEL_KIND, kind);
	mcp->ev.listed = true;
	mcp->ev.credits = fyai_evcore_window(&mcp->ev);
	mcp->events_supported = true;
	mcp_channel_set_epoch(mcp->channel,
			      (long long)time(NULL) * 1000000 + mcp->pid);
	mcp_channel_state_set(mcp->channel, MCP_CHAN_ACTIVE);
}

/* The window has room again: take the messages that wait, oldest first. */
static enum fyai_event_action mcp_channel_drain(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;
	struct fy_generic_builder *gb;
	fy_generic record;

	mcp->channel_drain = NULL;
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	while (gb && mcp_channel_queued(mcp->channel) && mcp->ev.credits) {
		record = mcp_channel_pop(mcp->channel, gb);
		if (fy_is_valid(record))
			fyai_evcore_receive(&mcp->ev, gb, record);
		else
			mcp_channel_lose(mcp->channel);
	}
	return FYAIEA_CONTINUE;
}

/* An acknowledgement runs within a publish: drain from the loop instead. */
static void mcp_channel_drain_later(struct fyai_mcp_ctx *mcp)
{
	struct fyai_event_loop *el;

	if (!mcp_channel_queued(mcp->channel) || !mcp->ev.credits || mcp->channel_drain)
		return;
	el = fyai_loop_get(mcp_owner(mcp)->loop);
	if (el)
		if (fyai_event_add_timer(el, 0, 0, mcp_channel_drain, mcp, &mcp->channel_drain))
			fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
				       "MCP: could not serve the waiting channel messages");
}

static void mcp_channel_close(struct fyai_mcp_ctx *mcp)
{
	if (mcp->channel_drain) {
		fyai_event_source_remove(mcp->channel_drain);
		mcp->channel_drain = NULL;
	}
	mcp_channel_release(mcp->channel);
}

/* notifications/claude/channel. */
void mcp_channel_message(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record;
	bool cut;
	int rc;

	/* Not asked for: the server is a tool server, and no more. */
	/* A message of a server with no channel is counted as lost. */
	if (!mcp->channel)
		mcp->channel = mcp_channel_create();
	if (!gb || !mcp_channel_active(mcp->channel)) {
		mcp_channel_lose(mcp->channel);
		return;
	}
	record = mcp_channel_record(mcp->channel, gb, params, &cut);
	if (fy_is_invalid(record)) {
		mcp_channel_lose(mcp->channel);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' sent a channel message with no "
			       "text content", mcp->name);
		return;
	}
	if (cut)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': a channel message was cut at "
			       "%d bytes", mcp->name, MCP_CHANNEL_CONTENT_MAX);
	/* Those that wait go first. */
	if (!mcp_channel_queued(mcp->channel) && mcp->ev.credits) {
		fyai_evcore_receive(&mcp->ev, gb, record);
		return;
	}
	rc = mcp_channel_push(mcp->channel, gb, record);
	if (rc) {
		mcp_channel_lose(mcp->channel);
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
void mcp_events_negotiated(struct fyai_mcp_ctx *mcp)
{
	mcp->events_supported = false;
	mcp->ev.listed = false;
	mcp->ev.kinds = fy_map_empty;
	if (mcp->events_wanted && !mcp_channel_configured(mcp->channel))
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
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

	kind = fy_mapping(mc->arena->gb, "name", fy_get(type, "name", ""),
			  "schema", fy_is_valid(schema) ? schema : fy_value(mc->arena->gb, true),
			  "delivery", fy_get(type, "delivery", fy_seq_empty),
			  "inputSchema", fy_get(type, "inputSchema",
					    fy_value(mc->arena->gb, true)));
	extra = fy_get(fy_get(type, "_meta", fy_map_empty),
		       MCP_META_KIND, fy_invalid);
	if (fy_is_mapping(extra))
		fy_foreach_key_value(key, value, extra)
			kind = fy_assoc(mc->arena->gb, kind, key, value);
	/* What the user set for the kind wins over what the server hints. */
	mine = fy_is_string(gname) ? fy_get(policy, fy_castp(&gname, ""),
					    fy_invalid) : fy_invalid;
	if (fy_is_mapping(mine))
		fy_foreach_key_value(key, value, mine)
			kind = fy_assoc(mc->arena->gb, kind, key, value);
	return kind;
}

fy_generic mcp_events_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic kinds, fy_generic result)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic list, kind, schema, gname;
	const char *name;

	list = fy_get(result, "events", fy_seq_empty);
	fy_foreach(kind, list) {
		/* A short string lives in its generic: keep it in scope. */
		gname = fy_get(kind, "name", fy_invalid);
		name = fy_is_string(gname) ? fy_castp(&gname, "") : "";
		kind = mcp_event_type_kind(mc, kind, mcp->event_policy);
		schema = fy_get(kind, "schema", fy_invalid);
		if (!fyai_evcore_word_valid(name, FYAI_EVCORE_KIND_MAX,
					    "-_.") ||
		    !(fy_is_mapping(schema) || fy_is_bool(schema))) {
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s' lists an event kind "
				       "'%.64s' without a valid name or schema; "
				       "it is ignored", mcp->name, name);
			continue;
		}
		kinds = fy_assoc(mc->arena->gb, kinds, name, kind);
	}
	return kinds;
}

static void mcp_events_relist_done(struct jsonrpc_request *req,
				   void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic result = jsonrpc_request_result(req);
	bool ok = jsonrpc_request_ok(req), more = false;
	char *cursor = NULL;

	if (ok) {
		mcp->event_relist_kinds = mcp_events_collect(mcp,
			mcp->event_relist_kinds, result);
		cursor = strdup(fy_get(result, "nextCursor", ""));
		ok = cursor != NULL;
	}
	jsonrpc_request_destroy(req);
	mcp->event_relist = NULL;
	if (ok && *cursor) {
		more = mcp_events_relist_submit(mcp, cursor);
		ok = more;
	}
	free(cursor);
	if (more)
		return;
	if (ok) {
		mcp->ev.kinds = mcp->event_relist_kinds;
		/* The actions and the subscriptions follow the kinds. */
		mcp_actions_apply(mcp);
		mcp_events_subscribe(mcp);
		fyai_mcp_publish_tools(fyai_mcp_state_ctx(mc));
	} else
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its event kinds, but "
			       "they could not be listed; the old ones stay",
			       mcp->name);
	mcp->event_relist_kinds = fy_invalid;
	if (mcp->events_dirty)
		mcp_events_relist(mcp);
}

static bool mcp_events_relist_submit(struct fyai_mcp_ctx *mcp,
				     const char *cursor)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;

	if (!gb)
		return false;
	params = cursor ? fy_mapping(gb, "cursor", cursor) : fy_map_empty;
	params = mcp_request_params(mcp, gb, params);
	mcp->event_relist = jsonrpc_request_submit(mcp->conn,
		"events/list", params, jsonrpc_conn_next_id(mcp->conn),
		false, mcp_events_relist_done, mcp);
	return mcp->event_relist != NULL;
}

/* The server changed its kinds: list them again, from the first page. */
void mcp_events_relist(struct fyai_mcp_ctx *mcp)
{
	if (!mcp->ev.listed)
		return;
	/* The pages in flight can be of the list before this change. */
	mcp->events_dirty = mcp->event_relist != NULL;
	if (mcp->event_relist)
		return;
	mcp->event_relist_kinds = fy_map_empty;
	if (!mcp_events_relist_submit(mcp, NULL))
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its event kinds, but "
			       "they could not be listed; the old ones stay",
			       mcp->name);
}

/*
 * Release connection-scoped event state. When @keep is true (attached source
 * entering its grace period), preserve the cursor, seen IDs, and counters.
 */
void mcp_events_release_keep(struct fyai_mcp_ctx *mcp, bool keep)
{
	if (mcp->event_relist) {
		jsonrpc_request_destroy(mcp->event_relist);
		mcp->event_relist = NULL;
	}
	if (mcp->tools_relist) {
		jsonrpc_request_destroy(mcp->tools_relist);
		mcp->tools_relist = NULL;
	}
	mcp_listen_release(mcp);
	mcp_ev_streams_release(mcp);
	mcp_channel_close(mcp);
	/* An event that waits for its decision is sent again next time. */
	mcp_decisions_release(mcp);
	if (!keep)
		fyai_evcore_release(&mcp->ev);
}

void mcp_events_release(struct fyai_mcp_ctx *mcp)
{
	mcp_events_release_keep(mcp, false);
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
bool mcp_action_bound(struct fyai_mcp_ctx *mcp, const char *tool)
{
	fy_generic name, kind;

	if (!mcp->ev.listed || !fy_is_mapping(mcp->ev.kinds))
		return false;
	fy_foreach_key_value(name, kind, mcp->ev.kinds)
		if (fy_is_valid(mcp_action_bind(kind, tool)))
			return true;
	return false;
}


/*
 * Offer the actions: each tool that a kind binds loses the arguments that
 * any kind binds, and takes `event`. Rebuilt from the tools as listed.
 */
void mcp_actions_apply(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = mc->arena->gb;
	fy_generic tool, schema, props, required, kname, kind, bind, arg, ptr;
	fy_generic out = fy_seq_empty, kept, item, dflt, fn, entry, actions;
	fy_generic gname, gdesc, full;
	const char *name, *desc, *kinds;
	bool bound;

	if (!fy_is_sequence(mcp->tools_raw) || !fy_is_mapping(mcp->ev.kinds))
		return;
	fy_foreach_key_value(kname, kind, mcp->ev.kinds) {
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
		if (*name && mcp_action_bound(mcp, name) && fy_is_mapping(schema)) {
			props = fy_get(schema, "properties", fy_map_empty);
			required = fy_get(schema, "required", fy_seq_empty);
			fy_foreach_key_value(kname, kind, mcp->ev.kinds) {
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
			"name", fy_sprintfa(MCP_PREFIX "%s__%s", mcp->name, name),
			"description", full,
			"parameters", schema);
		entry = fy_mapping(gb, "type", "function", "function", fn);
		out = fy_append(gb, out, entry);
	}
	mcp->tools = out;
}


/* How to answer the event: its actions, the names the model calls. */
static void mcp_event_answer_line(struct fyai_mcp_ctx *mcp, FILE *mf,
				  const char *kind, const char *id)
{
	fy_generic actions = fy_get(fy_get(mcp->ev.kinds, kind, fy_invalid),
				    "actions", fy_invalid), tool, v;
	const char *sep = "";

	if (!fy_is_mapping(actions) || !fy_len(actions))
		return;
	fprintf(mf, "\nAnswer with ");
	fy_foreach_key_value(tool, v, actions) {
		fprintf(mf, "%s" MCP_PREFIX "%s__%s", sep, mcp->name,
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
fy_generic mcp_action_args(struct fyai_mcp_ctx *mcp,
				  struct fy_generic_builder *gb,
				  const char *tool, fy_generic args,
				  const char **idp, char **whyp)
{
	struct fyai_evrecord *r, *found = NULL;
	fy_generic named = fy_get(args, "event", fy_invalid), bind, data, v;
	fy_generic key, ptr, out = fy_map_empty;
	const char *open = NULL;
	unsigned int i, count = 0;

	for (i = 0; i < FYAI_EVCORE_RECORDS; i++) {
		r = &mcp->ev.records[i];
		if (!r->id || fy_is_invalid(mcp_action_bind(fy_get(
				mcp->ev.kinds, r->kind, fy_invalid), tool)))
			continue;
		if (fy_is_string(named)) {
			if (!strcmp(r->id, fy_castp(&named, "")))
				found = r;
			continue;
		}
		if (r->answered)
			continue;
		found = r;
		count++;
		open = open ? fy_sprintfa("%s, %s", open, r->id) : r->id;
	}
	if (fy_is_string(named) && !found) {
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
	data = parse_json_string(gb, found->data);
	bind = mcp_action_bind(fy_get(mcp->ev.kinds, found->kind,
				      fy_invalid), tool);
	fy_foreach_key_value(key, v, args)
		if (!fy_equal(key, "event"))
			out = fy_assoc(gb, out, key, v);
	fy_foreach_key_value(key, ptr, bind) {
		v = fy_is_string(ptr) ?
		    fyai_evcore_pointer(data, fy_castp(&ptr, "")) : fy_invalid;
		if (fy_is_invalid(v)) {
			*whyp = mcp_strf("tool error: the event '%s' has no "
					 "value for %s", found->id,
					 fy_castp(&key, "?"));
			return fy_invalid;
		}
		out = fy_assoc(gb, out, key, v);
	}
	*idp = found->id;
	return out;
}

/* An action answered its event: it is no longer open. */
void mcp_event_answered(struct fyai_mcp *mc, const char *server,
			       const char *id)
{
	struct fyai_mcp_ctx *mcp = mcp_find_server(mc, server);

	if (mcp)
		fyai_evcore_answered(&mcp->ev, id);
}

static void mcp_decision_unlink(struct mcp_decision *d)
{
	struct mcp_decision **link = &d->mcp->decisions;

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

void mcp_decisions_release(struct fyai_mcp_ctx *mcp)
{
	struct mcp_decision *d;

	while ((d = mcp->decisions)) {
		mcp->decisions = d->next;
		mcp_decision_free(d);
	}
}

/* The event goes to the model now, with the decision when there is one. */
static void mcp_decision_wake(struct mcp_decision *d)
{
	struct fyai_mcp *mc = mcp_owner(d->mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record = gb ? parse_json_string(gb, d->record) : fy_invalid;

	if (fy_is_mapping(record))
		fyai_evcore_deliver(&d->mcp->ev, gb, record, d->cursor, d->line);
	else
		fyai_diag_type(mc->diag, FYAIET_WARNING, "an event of MCP "
			       "server '%s' was lost; the server sends it again",
			       d->mcp->name);
	mcp_decision_unlink(d);
	mcp_decision_free(d);
}

/*
 * The event was handled without the model: it is acknowledged with the
 * credit it held, and without a cursor, as a drop of a rule is.
 */
static void mcp_decision_handled(struct mcp_decision *d, const char *how)
{
	struct fyai_mcp_ctx *mcp = d->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic record = gb ? parse_json_string(gb, d->record) : fy_invalid;
	fy_generic id = fy_get(record, "id", fy_invalid);

	fyai_evcore_credit(&mcp->ev);
	if (!strcmp(how, "dropped"))
		mcp->ev.dropped++;
	if (gb && fy_is_string(id) && mcp->conn && !jsonrpc_conn_closed(mcp->conn))
		fyai_evcore_tell_handled(&mcp->ev, gb, fy_castp(&id, ""), how);
	fyai_diag_tracef("event", "%s '%s' of '%s' by the decider '%s'", how,
			 fy_castp(&id, "?"), mcp->name, d->decider);
	mcp_sources_publish(mc);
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
	struct fyai_mcp *mc = mcp_owner(d->mcp);

	(void)request;
	if (fyai_event_defer(fyai_loop_get(mc->loop), mcp_decision_reply_reap, d))
		fyai_diag_type(mc->diag, FYAIET_WARNING, "the reply of a "
			       "decision of '%s' was not collected", d->mcp->name);
}

/* Answer with the bound reply action of the kind, if it has one. */
static bool mcp_decision_reply(struct mcp_decision *d,
			       struct fy_generic_builder *gb,
			       fy_generic record, fy_generic args)
{
	struct fyai_mcp_ctx *mcp = d->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic kind = fy_get(record, "kind", fy_invalid);
	fy_generic id = fy_get(record, "id", fy_invalid);

	if (fy_is_invalid(mcp_action_bind(fy_get(mcp->ev.kinds,
			fy_castp(&kind, ""), fy_invalid), "reply")))
		return false;
	d->call = fyai_mcp_call_submit(mc,
		fy_sprintfa(MCP_PREFIX "%s__reply", mcp->name),
		fy_assoc(gb, args, "event", id), mcp_decision_reply_done, d);
	return d->call != NULL;
}

/* The child gave its decision: carry it out. */
static void mcp_decision_done(void *data, int status, const char *out)
{
	struct mcp_decision *d = data;
	struct fyai_mcp *mc = mcp_owner(d->mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);
	fy_generic answer, choice, args, record, secs;
	const char *name, *json;
	long long seconds;

	d->job = NULL;			/* the job frees itself after this */
	answer = gb && status == 0 ? parse_json_string(gb, out) : fy_invalid;
	choice = fy_get(answer, "decision", fy_invalid);
	if (!fy_is_string(choice)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s': the "
			       "decider '%s' gave no decision (%s); the event "
			       "wakes the model", d->mcp->name, d->decider,
			       status < 0 ? "it took too long" :
			       fy_is_string(fy_get(answer, "error", fy_invalid)) ?
			       fy_get(answer, "error", "failed") : "it failed");
		d->line = strdup(fy_sprintfa("The decider %s gave no decision.",
					      d->decider));
		mcp_decision_wake(d);
		return;
	}
	d->mcp->ev.decided++;
	name = fy_castp(&choice, "");
	args = fy_get(answer, "arguments", fy_map_empty);
	json = emit_json_string(gb, args);
	d->line = strdup(fy_sprintfa("The decider %s chose %s: %s", d->decider,
				      name, json ? json : "{}"));
	if (!strcmp(name, "drop")) {
		mcp_decision_handled(d, "dropped");
		return;
	}
	record = parse_json_string(gb, d->record);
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
static void mcp_decision_start(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb, fy_generic rule,
			       fy_generic record, const char *cursor)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);
	fy_generic decider = fy_get(rule, "decide", fy_invalid);
	long long timeout = fy_get(rule, "timeout", (long long)MCP_DECIDE_TIMEOUT);
	const char *json, *spec, *why = NULL;
	struct mcp_decision *d;
	fy_generic resolved;

	/*
	 * The child is given what this session resolved, the decider and where
	 * its requests go: the settings of this invocation are not stored.
	 */
	resolved = fyai_decider_get(mc->cfg, gb, fy_castp(&decider, ""), &why);
	spec = fy_is_mapping(resolved) ? emit_json_string(gb, resolved) : NULL;
	d = calloc(1, sizeof(*d));
	json = emit_json_string(gb, record);
	if (!d || !json || !spec)
		goto lost;
	d->mcp = mcp;
	d->decider = strdup(fy_castp(&decider, ""));
	d->record = strdup(json);
	d->cursor = cursor && *cursor ? strdup(cursor) : NULL;
	if (!d->decider || !d->record || (cursor && *cursor && !d->cursor))
		goto lost;
	d->next = mcp->decisions;
	mcp->decisions = d;
	d->job = fyai_selfjob_decide_start(ctx, spec, d->record, fy_seq_empty,
					   timeout > 0 ? timeout * 1000 : 0,
					   mcp_decision_done, d);
	if (!d->job) {
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s': the "
			       "decider '%s' could not start; the event wakes "
			       "the model", mcp->name, d->decider);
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
	fyai_evcore_credit(&mcp->ev);
	fyai_diag_type(mc->diag, FYAIET_WARNING, "an event of MCP server '%s' "
		       "could not be decided%s%s", mcp->name, why ? ": " : "",
		       why ? why : "");
}



/*
 * Event core transport over MCP: incoming events arrive as server
 * notifications, and acknowledgements go back as client notifications.
 */
static struct fyai_mcp_ctx *mcp_of_core(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_mcp_ctx, ev);
}

static const char *mcp_ev_name(const struct fyai_evcore *core)
{
	return mcp_of_core(core)->name;
}

static struct fyai_ctx *mcp_ev_ctx(struct fyai_evcore *core)
{
	return fyai_mcp_state_ctx(mcp_owner(mcp_of_core(core)));
}

static struct fy_generic_builder *mcp_ev_transient(struct fyai_evcore *core)
{
	return fyai_transient_get(mcp_owner(mcp_of_core(core))->transient);
}

static struct fy_generic_builder *mcp_ev_arena(struct fyai_evcore *core)
{
	return mcp_owner(mcp_of_core(core))->arena->gb;
}

static struct fyai_diag *mcp_ev_diag(struct fyai_evcore *core)
{
	return mcp_owner(mcp_of_core(core))->diag;
}

static struct fyai_cfg *mcp_ev_cfg(struct fyai_evcore *core)
{
	return mcp_owner(mcp_of_core(core))->cfg;
}

/* Find the event core for @name (active or in detached grace period). */
static struct fyai_evcore *mcp_ev_find(void *owner, const char *name)
{
	struct fyai_mcp_ctx *mcp = mcp_find_server(owner, name);

	/* Late acknowledgements still apply during the detached grace period. */
	if (!mcp)
		mcp = mcp_find_detached(owner, name);
	if (mcp && mcp->detached)
		return &mcp->ev;
	if (!mcp || !mcp->events_supported || !mcp->conn ||
	    jsonrpc_conn_closed(mcp->conn))
		return NULL;
	return &mcp->ev;
}

/*
 * Tell a source that has the delivery extension what became of an event.
 * Others are told nothing; the cursor is the authority.
 */
static void mcp_delivery_outcome(struct fyai_mcp_ctx *mcp,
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
	(void)jsonrpc_notify(mcp->conn, MCP_NOTIFY_OUTCOME, params);
}

static void mcp_ev_ack(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       const char *id, const char *cursor, const char *branch,
		       bool published)
{
	/* The cursor is stored, not sent; the source may be told the outcome. */
	mcp_delivery_outcome(mcp_of_core(core), gb, id, published ?
			     "published" : "dropped", cursor, branch, NULL);
	mcp_ev_window_reopen(mcp_of_core(core));
}

static void mcp_ev_reject(struct fyai_evcore *core,
			  struct fy_generic_builder *gb, fy_generic params,
			  fy_generic problems)
{
	struct fyai_mcp_ctx *mcp = mcp_of_core(core);
	fy_generic id = fy_get(params, "id", fy_null);

	if (!mcp->delivery || mcp->detached || !fy_is_string(id))
		return;
	(void)jsonrpc_notify(mcp->conn, MCP_NOTIFY_OUTCOME, fy_mapping(gb,
		"eventId", id, "outcome", "rejected", "problems", problems));
}

static void mcp_ev_handled(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, const char *id,
			   long long credits, const char *how)
{
	bool expired = !strcmp(how, "expired");
	bool superseded = !strcmp(how, "superseded");

	(void)credits;
	mcp_delivery_outcome(mcp_of_core(core), gb, id,
			     expired || superseded ? "dropped" : how, NULL,
			     NULL, expired ? "expired" :
			     superseded ? "superseded" : NULL);
	mcp_ev_window_reopen(mcp_of_core(core));
}

static void mcp_ev_duplicate(struct fyai_evcore *core,
			     struct fy_generic_builder *gb, const char *id)
{
	mcp_delivery_outcome(mcp_of_core(core), gb, id, "duplicate", NULL, NULL,
			     NULL);
}

static void mcp_ev_publish(struct fyai_evcore *core)
{
	mcp_sources_publish(mcp_owner(mcp_of_core(core)));
}

static bool mcp_ev_has_conv(struct fyai_evcore *core)
{
	return mcp_owner(mcp_of_core(core))->conv_sink != NULL;
}

static int mcp_ev_conv_sink(struct fyai_evcore *core, const char *id,
			    const char *branch, const char *from, char *text,
			    void (*ack)(void *, bool), void *ackdata,
			    const struct fyai_event_age *age)
{
	struct fyai_mcp *mc = mcp_owner(mcp_of_core(core));

	return mc->conv_sink(mc->conv_sink_data, mcp_of_core(core)->name, id,
			     branch, from, text, ack, ackdata, age);
}

static void mcp_ev_decide(struct fyai_evcore *core,
			  struct fy_generic_builder *gb, fy_generic rule,
			  fy_generic record, const char *cursor)
{
	mcp_decision_start(mcp_of_core(core), gb, rule, record, cursor);
}

static void mcp_ev_answer_line(struct fyai_evcore *core, FILE *mf,
			       const char *kind, const char *id)
{
	mcp_event_answer_line(mcp_of_core(core), mf, kind, id);
}

const struct fyai_evcore_ops mcp_ev_ops = {
	.resends = true,
	.noun = "MCP server",
	.name = mcp_ev_name,
	.session = mcp_ev_ctx,
	.transient = mcp_ev_transient,
	.arena = mcp_ev_arena,
	.diag = mcp_ev_diag,
	.cfg = mcp_ev_cfg,
	.find = mcp_ev_find,
	.ack = mcp_ev_ack,
	.reject = mcp_ev_reject,
	.handled = mcp_ev_handled,
	.duplicate = mcp_ev_duplicate,
	.overflow = mcp_ev_window_full,
	.publish = mcp_ev_publish,
	.has_conv = mcp_ev_has_conv,
	.conv_sink = mcp_ev_conv_sink,
	.decide = mcp_ev_decide,
	.answer_line = mcp_ev_answer_line,
};
