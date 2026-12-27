/*
 * fyai_mcp_source.c - sources that the model starts and sources that attach
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/*
 * Defaults for attached event sources: state retention grace period (seconds)
 * after disconnect, and the heartbeat of its events (seconds). A source that
 * is silent for three heartbeats is detached.
 */
#define MCP_ATTACH_GRACE	300
#define MCP_ATTACH_HEARTBEAT	30

/* A source that the model started holds the scope while it lives. */
static void mcp_hold(struct fyai_mcp_ctx *mcp, bool hold)
{
	struct fyai_mcp *mc = fymcp_owner(mcp);

	if (mcp->held == hold)
		return;
	mcp->held = hold;
	mc->host->hold(mc->host_data, hold);
}

void fyai_mcp_source_hold(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = fymcp_find_server(mc, name);

	if (mcp)
		mcp_hold(mcp, true);
}

bool fyai_mcp_server_name_valid(const char *name)
{
	return fymcp_server_name_valid(name);
}

/*
 * Remove @mcp from active lookups, fail pending waiters, and close its pipes.
 * Retain the struct in @mc->conns until session teardown so in-flight
 * connection callbacks can finish safely.
 */
static void mcp_remove_keep(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
			    const char *why, bool keep)
{
	/* An event that waits for its decision is not taken. */
	fymcp_events_release_keep(mcp, keep);
	if (mcp->startup) {
		if (mcp->startup->timer)
			fyai_event_source_remove(mcp->startup->timer);
		fyrpc_request_destroy(mcp->startup->req);
		free(mcp->startup->cursor);
		free(mcp->startup);
		mcp->startup = NULL;
	}
	mcp->removed = true;
	mcp->state = FYMCP_SRV_FAILED;
	if (mcp->transport == FYMCP_TRANSPORT_TUNNEL)
		fyrpc_conn_tunnel_close(mcp->conn, why);
	else
		fyrpc_conn_shutdown(mcp->conn, why);
	fymcp_teardown_begin(mc, mcp);
	mcp_hold(mcp, false);
	fyai_mcp_publish_tools(mc);
	(void)mc->host->tools_apply(mc->host_data);
	fymcp_sources_publish(mc);
}

static void mcp_remove(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
		       const char *why)
{
	mcp_remove_keep(mc, mcp, why, false);
}

bool fyai_mcp_source_stop(struct fyai_mcp *mc, const char *name,
			  const char **whyp)
{
	struct fyai_mcp_ctx *mcp = mc ? fymcp_find_server(mc, name) : NULL;

	*whyp = NULL;
	if (!mcp || !mcp->events_wanted)
		return false;
	if (!mcp->by_model) {
		*whyp = "a configured source is not stopped by cancel";
		return false;
	}
	mcp_remove(mc, mcp, "the source was stopped");
	return true;
}

/*
 * Grace timer callback for a detached source. Drops in-memory state (only the
 * persisted project cursor remains); subsequent late acknowledgements are
 * ignored and the generator replays unacknowledged events.
 */
static enum fyai_event_action mcp_attach_grace_over(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;

	mcp->grace_timer = NULL;
	if (!mcp->detached)
		return FYAIEA_CONTINUE;
	mcp->detached = false;
	fymcp_feed(mcp)->release(mcp->feed);
	fymcp_sources_publish(fymcp_owner(mcp));
	return FYAIEA_CONTINUE;
}

/*
 * Transfer cursor, seen event IDs, and counters from detached source @old to
 * newly attached @mcp, and expire @old.
 */
static void mcp_attach_inherit(struct fyai_mcp_ctx *mcp,
			       struct fyai_mcp_ctx *old)
{

	fymcp_feed(mcp)->inherit(mcp->feed, old->feed);
	if (old->grace_timer) {
		fyai_event_source_remove(old->grace_timer);
		old->grace_timer = NULL;
	}
	old->detached = false;
}

/*
 * Attach an external event source under @name. Outbound frames use @send;
 * the caller feeds inbound frames to fyai_mcp_attach_receive(). First claim
 * wins: names already held by an active source or configured as a spawned
 * server fail with a diagnostic in *@whyp.
 *
 * Source policy (principals, trust, route, conversation, grace, ping) comes
 * from `sources.<name>` (or a legacy `mcp.servers.<name>` entry with
 * `attach: true`). Unconfigured names are accepted with defaults only when
 * `sources_attach` is `any`.
 *
 * If a detached source of the same @name is still within its grace period,
 * the new attachment inherits its cursor, seen IDs, and counters regardless
 * of generator identity. After the grace period expires, only the persisted
 * project cursor remains. Invokes @lost(@userdata) when ping liveness fails
 * so the caller closes the generator connection.
 *
 * Returns 0 on success, or -1 on error (with optional reason in *@whyp).
 */
int fyai_mcp_attach(struct fyai_mcp *mc, const char *name,
		    int (*send)(void *userdata, fy_generic frame),
		    void (*lost)(void *userdata), void *userdata,
		    const char **whyp)
{
	const struct fyai_mcp_options opt = fymcp_options(mc);
	fy_generic servers = opt.servers, config = fy_map_empty;
	fy_generic sources = opt.sources;
	fy_generic entry, listed;
	struct fyai_mcp_ctx *mcp, *old, **tail;
	const char *mode;
	long long grace, heartbeat;

	*whyp = NULL;
	if (!fymcp_server_name_valid(name)) {
		*whyp = "the name of the source is not valid";
		return -1;
	}
	if (fymcp_find_server(mc, name)) {
		*whyp = "a source of that name runs already";
		return -1;
	}
	entry = fy_is_mapping(servers) ? fy_get(servers, name, fy_invalid) :
					 fy_invalid;
	if (fy_is_valid(entry) &&
	    (!fy_is_mapping(entry) || !fy_get(entry, "attach", false))) {
		*whyp = "the name belongs to a configured server that fyai "
			"starts";
		return -1;
	}
	/*
	 * Look up policy in `sources`, falling back to legacy `mcp.servers`
	 * entries marked `attach: true`.
	 */
	listed = fy_is_mapping(sources) ? fy_get(sources, name, fy_invalid) :
					  fy_invalid;
	if (fy_is_valid(listed)) {
		if (!fy_is_mapping(listed) || !fy_get(listed, "attach", true)) {
			*whyp = "the source is listed with attach: false";
			return -1;
		}
		config = listed;
	} else if (fy_is_valid(entry)) {
		config = entry;
	} else {
		mode = fy_castp(&opt.sources_attach, "listed");
		if (strcmp(mode, "any")) {
			*whyp = "the source is not listed in `sources`: list "
				"it, or set sources_attach: any";
			return -1;
		}
	}
	if (fy_is_valid(fy_get(config, "ping", fy_invalid))) {
		*whyp = "`ping` is gone: the source sends heartbeats; set "
			"`heartbeat` (seconds) instead";
		return -1;
	}
	mcp = calloc(1, sizeof(*mcp));
	if (!mcp) {
		*whyp = "out of memory";
		return -1;
	}
	mcp->owner = mc;
	if (fymcp_feed_open(mcp)) {
		*whyp = "out of memory";
		free(mcp);
		return -1;
	}
	fymcp_ctx_init_generics(mcp);
	mcp->state = FYMCP_SRV_CONNECTING;
	mcp->pid = -1;
	mcp->stdin_fd = -1;
	mcp->stdout_fd = -1;
	mcp->transport = FYMCP_TRANSPORT_TUNNEL;
	mcp->auth_mode = FYMCP_AUTH_BEARER;
	mcp->attached = true;
	mcp->events_wanted = true;
	mcp->name = fy_gb_intern_string(fymcp_gb(mc), name);
	mcp->protocol_version = fy_gb_intern_string(fymcp_gb(mc),
					fymcp_options(mc).protocol_version);
	mcp->legacy_version = mcp->protocol_version;
	mcp->proto_mode = FYMCP_PROTO_MODERN;
	mcp->era = FYMCP_ERA_UNKNOWN;
	mcp->timeout = fymcp_options(mc).timeout;
	grace = fy_get(config, "grace", (long long)MCP_ATTACH_GRACE);
	heartbeat = fy_get(config, "heartbeat", (long long)MCP_ATTACH_HEARTBEAT);
	mcp->grace_s = grace < 0 ? 0 : grace;
	mcp->heartbeat_s = heartbeat < 1 ? MCP_ATTACH_HEARTBEAT : heartbeat;
	mcp->lost = lost;
	mcp->lost_data = userdata;
	if (mcp->name && mcp->protocol_version &&
	    !fymcp_feed(mcp)->policy(mcp->feed, config))
		mcp->conn = fyrpc_conn_tunnel(mc->host->rpc_cfg(mc->host_data),
				mcp->timeout, mcp->name, "mcp", send, userdata);
	if (!mcp->conn || fyrpc_conn_serve(mcp->conn, fymcp_serve, mcp)) {
		*whyp = "the source cannot be set up (see the configuration of "
			"its route)";
		fyrpc_conn_destroy(mcp->conn);
		fymcp_channel_destroy(mcp->channel);
		fymcp_feed(mcp)->destroy(mcp->feed);
		free(mcp);
		return -1;
	}
	/* Resume state from a detached grace-period entry, or load stored cursor. */
	old = fymcp_find_detached(mc, name);
	if (old)
		mcp_attach_inherit(mcp, old);
	else
		fymcp_feed(mcp)->load_cursor(mcp->feed, name);
	tail = &mc->conns;
	while (*tail)
		tail = &(*tail)->next;
	*tail = mcp;
	mc->invocation = true;
	return 0;
}

/* Return a heap-allocated copy of @name's current cursor, or NULL. */
char *fyai_mcp_attach_cursor(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mc ? fymcp_find_server(mc, name) : NULL;

	const char *cursor = mcp ? fymcp_feed(mcp)->cursor(mcp->feed) : NULL;

	return cursor ? strdup(cursor) : NULL;
}

/* Start the MCP handshake (initialize, then kind discovery) for @name. */
void fyai_mcp_attach_begin(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = fymcp_find_server(mc, name);

	if (!mcp || !mcp->attached || mcp->startup)
		return;
	fymcp_startup_begin(mcp);
}

/* Deliver an inbound JSON-RPC frame from attached source @name. */
void fyai_mcp_attach_receive(struct fyai_mcp *mc, const char *name,
			     fy_generic frame)
{
	struct fyai_mcp_ctx *mcp = mc ? fymcp_find_server(mc, name) : NULL;

	if (mcp && mcp->attached)
		fyrpc_conn_tunnel_receive(mcp->conn, frame);
}

/*
 * Detach attached source @name after disconnect or liveness failure. Removes
 * it from active lookups; if @grace_s > 0, preserves state for late
 * acknowledgements and reconnection (see fyai_mcp_attach()). Otherwise drops
 * all in-memory state immediately.
 */
void fyai_mcp_detach(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mc ? fymcp_find_server(mc, name) : NULL;
	struct fyai_event_loop *el;
	bool keep;

	if (!mcp || !mcp->attached)
		return;
	el = fyai_loop_get(mc->loop);
	keep = mcp->grace_s > 0 && el && !mc->stopping;
	mcp_remove_keep(mc, mcp, "the source detached", keep);
	if (!keep)
		return;
	mcp->detached = true;
	if (fyai_event_add_timer(el, mcp->grace_s * 1000, 0,
				 mcp_attach_grace_over, mcp,
				 &mcp->grace_timer)) {
		mcp->detached = false;
		fymcp_feed(mcp)->release(mcp->feed);
	}
}
