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

/*
 * source_start: the model starts an event source, an MCP server with the
 * Events extension on standard input and output. Its command runs
 * through /bin/sh under the tool sandbox, in @workdir, and lives for the
 * session; cancel stops it.
 */
fy_generic mcp_source_start_tool(struct fyai_ctx *ctx, fy_generic args,
					bool *okp)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_mcp *mc = ctx->mcp;
	fy_generic name_v = fy_get(args, "name", fy_invalid);
	fy_generic command = fy_get(args, "command", fy_invalid);
	fy_generic workdir = fy_get(args, "workdir", fy_invalid), config;
	struct fyai_mcp_ctx *mcp;
	const char *name = fy_castp(&name_v, "");
	char *diag;

	*okp = false;
	if (!mcp_server_name_valid(name))
		return fy_value(gb, "tool error: name the source with letters, "
				"digits, '-' or '_'");
	if (!fy_is_string(command) || fy_empty(command))
		return fy_value(gb, "tool error: give the command of the source");
	if (mcp_find_server(mc, name))
		return fy_stringf(gb, "tool error: a source or MCP server named "
				  "'%s' exists already; use another name", name);
	config = fy_mapping(gb, "command", "/bin/sh",
		"args", fy_sequence(gb, "-c", command),
		"events", true, "_fyai_by_model", true);
	if (fy_is_string(workdir) && !fy_empty(workdir))
		config = fy_assoc(gb, config, "cwd", workdir);
	if (fyai_mcp_add(mc, name, config)) {
		diag = fyai_diag_string(mc->diag);
		fyai_diag_reset(mc->diag);
		return fy_stringf(gb, "tool error: the source could not start%s%s",
				  diag && *diag ? ": " : "", diag ? diag : "");
	}
	mcp = mcp_find_server(mc, name);
	if (mcp)
		fyai_scope_pin(ctx->scope, &mcp->pin);
	*okp = true;
	return fy_stringf(gb, "[source '%s' starting]\n"
		"Its events reach you between your tool calls, and its actions "
		"become tools when it is up. `wait` with `for: %s` holds your "
		"turn until its next event, `list` with kind `sources` shows it, "
		"and `cancel` stops it.", name, name);
}

/*
 * Remove @mcp from active lookups, fail pending waiters, and close its pipes.
 * Retain the struct in @mc->conns until session teardown so in-flight
 * connection callbacks can finish safely.
 */
static void mcp_remove_keep(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
			    const char *why, bool keep)
{
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);

	/* An event that waits for its decision is not taken. */
	mcp_events_release_keep(mcp, keep);
	if (mcp->startup) {
		if (mcp->startup->timer)
			fyai_event_source_remove(mcp->startup->timer);
		jsonrpc_request_destroy(mcp->startup->req);
		free(mcp->startup->cursor);
		free(mcp->startup);
		mcp->startup = NULL;
	}
	mcp->removed = true;
	mcp->state = MCP_SRV_FAILED;
	if (mcp->transport == MCP_TRANSPORT_TUNNEL)
		jsonrpc_conn_tunnel_close(mcp->conn, why);
	else
		jsonrpc_conn_shutdown(mcp->conn, why);
	mcp_teardown_begin(mc, mcp);
	fyai_scope_unpin(ctx->scope, &mcp->pin);
	fyai_mcp_publish_tools(ctx);
	(void)fyai_request_state_apply(ctx);
	mcp_sources_publish(mc);
}

static void mcp_remove(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
		       const char *why)
{
	mcp_remove_keep(mc, mcp, why, false);
}

bool fyai_mcp_source_stop(struct fyai_mcp *mc, const char *name,
			  const char **whyp)
{
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;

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
	fyai_evcore_release(&mcp->ev);
	mcp_sources_publish(mcp_owner(mcp));
	return FYAIEA_CONTINUE;
}

/*
 * Transfer cursor, seen event IDs, and counters from detached source @old to
 * newly attached @mcp, and expire @old.
 */
static void mcp_attach_inherit(struct fyai_mcp_ctx *mcp,
			       struct fyai_mcp_ctx *old)
{
	unsigned int i;

	free(mcp->ev.cursor);
	mcp->ev.cursor = old->ev.cursor;
	old->ev.cursor = NULL;
	mcp->ev.kcursors = old->ev.kcursors;
	old->ev.kcursors = NULL;
	for (i = 0; i < FYAI_EVCORE_SEEN; i++) {
		mcp->ev.seen[i] = old->ev.seen[i];
		old->ev.seen[i] = NULL;
	}
	mcp->ev.seen_next = old->ev.seen_next;
	mcp->ev.received = old->ev.received;
	mcp->ev.delivered = old->ev.delivered;
	mcp->ev.rejected = old->ev.rejected;
	mcp->ev.resent = old->ev.resent;
	mcp->ev.dropped = old->ev.dropped;
	mcp->ev.expired = old->ev.expired;
	mcp->ev.decided = old->ev.decided;
	free(mcp->ev.last);
	mcp->ev.last = old->ev.last;
	old->ev.last = NULL;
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
	fy_generic servers = mc->cfg->mcp_servers, config = fy_map_empty;
	fy_generic sources = fy_get(mc->cfg->config_doc, "sources", fy_invalid);
	fy_generic entry, listed;
	struct fyai_mcp_ctx *mcp, *old, **tail;
	const char *mode;
	long long grace, heartbeat;

	*whyp = NULL;
	if (!mcp_server_name_valid(name)) {
		*whyp = "the name of the source is not valid";
		return -1;
	}
	if (mcp_find_server(mc, name)) {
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
		mode = fy_get(mc->cfg->config_doc, "sources_attach", "listed");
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
	fyai_evcore_init(&mcp->ev, &mcp_ev_ops, mc);
	mcp_ctx_init_generics(mcp);
	mcp->state = MCP_SRV_CONNECTING;
	mcp->pid = -1;
	mcp->stdin_fd = -1;
	mcp->stdout_fd = -1;
	mcp->transport = MCP_TRANSPORT_TUNNEL;
	mcp->auth_mode = MCP_AUTH_BEARER;
	mcp->attached = true;
	mcp->events_wanted = true;
	mcp->ev.kinds = fy_map_empty;
	mcp->name = fy_gb_intern_string(mc->cfg->gb, name);
	mcp->protocol_version = fy_gb_intern_string(mc->cfg->gb,
					mc->cfg->mcp_protocol_version);
	mcp->legacy_version = mcp->protocol_version;
	mcp->proto_mode = MCP_PROTO_MODERN;
	mcp->era = MCP_ERA_UNKNOWN;
	mcp->timeout = mc->cfg->mcp_timeout;
	grace = fy_get(config, "grace", (long long)MCP_ATTACH_GRACE);
	heartbeat = fy_get(config, "heartbeat", (long long)MCP_ATTACH_HEARTBEAT);
	mcp->grace_s = grace < 0 ? 0 : grace;
	mcp->heartbeat_s = heartbeat < 1 ? MCP_ATTACH_HEARTBEAT : heartbeat;
	mcp->lost = lost;
	mcp->lost_data = userdata;
	if (mcp->name && mcp->protocol_version && !fyai_evcore_policy(&mcp->ev,
								      config))
		mcp->conn = jsonrpc_conn_tunnel(fyai_jsonrpc_cfg(fyai_mcp_state_ctx(mc)),
				mcp->timeout, mcp->name, "mcp", send, userdata);
	if (!mcp->conn || jsonrpc_conn_serve(mcp->conn, mcp_serve, mcp)) {
		*whyp = "the source cannot be set up (see the configuration of "
			"its route)";
		jsonrpc_conn_destroy(mcp->conn);
		mcp_channel_destroy(mcp->channel);
		free(mcp);
		return -1;
	}
	/* Resume state from a detached grace-period entry, or load stored cursor. */
	old = mcp_find_detached(mc, name);
	if (old)
		mcp_attach_inherit(mcp, old);
	else
		mcp->ev.cursor = fyai_inbox_cursor(fyai_mcp_state_ctx(mc), name);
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
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;

	return mcp && mcp->ev.cursor ? strdup(mcp->ev.cursor) : NULL;
}

/* Start the MCP handshake (initialize, then kind discovery) for @name. */
void fyai_mcp_attach_begin(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mcp_find_server(mc, name);

	if (!mcp || !mcp->attached || mcp->startup)
		return;
	mcp_startup_begin(mcp);
}

/* Deliver an inbound JSON-RPC frame from attached source @name. */
void fyai_mcp_attach_receive(struct fyai_mcp *mc, const char *name,
			     fy_generic frame)
{
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;

	if (mcp && mcp->attached)
		jsonrpc_conn_tunnel_receive(mcp->conn, frame);
}

/*
 * Detach attached source @name after disconnect or liveness failure. Removes
 * it from active lookups; if @grace_s > 0, preserves state for late
 * acknowledgements and reconnection (see fyai_mcp_attach()). Otherwise drops
 * all in-memory state immediately.
 */
void fyai_mcp_detach(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;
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
		fyai_evcore_release(&mcp->ev);
	}
}
