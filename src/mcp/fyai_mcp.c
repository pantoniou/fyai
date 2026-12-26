/*
 * fyai_mcp.c - minimal MCP Streamable HTTP client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

static void mcp_stdio_stop(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp);

const char *mcp_transport_name(enum mcp_transport transport)
{
	return transport == MCP_TRANSPORT_STDIO ? "stdio" :
	       transport == MCP_TRANSPORT_TUNNEL ? "tunnel" : "http";
}

/* Keep @s for the life of the process, in the builder of the configuration. */
const char *mcp_keep(struct fyai_mcp *mc, const char *s)
{
	const char *kept;

	if (!s)
		return NULL;
	kept = fy_gb_intern_string(mc->cfg->gb, s);
	fyai_diag_check(mc->diag, kept, err_out, "cannot keep '%s'", s);
	return kept;
err_out:
	return NULL;
}

void mcp_set_error(struct fyai_mcp_ctx *mcp, const char *fmt, ...)
{
	va_list ap;
	char *message;

	va_start(ap, fmt);
	message = fy_vsprintfa(fmt, ap);
	va_end(ap);
	mcp->last_error = fy_gb_intern_string(mcp_owner(mcp)->cfg->gb, message);
}

bool mcp_server_name_valid(const char *name)
{
	const unsigned char *p = (const unsigned char *)name;

	if (!p || !*p)
		return false;
	for (; *p; p++)
		if (!isalnum(*p) && *p != '_' && *p != '-')
			return false;
	return true;
}

/*
 * Set each generic of a new server context: zero memory is an empty
 * sequence, not fy_invalid.
 */
void mcp_ctx_init_generics(struct fyai_mcp_ctx *mcp)
{
	mcp->tools = fy_seq_empty;
	mcp->tools_raw = fy_invalid;
	mcp->tools_new = fy_invalid;
	mcp->tools_raw_new = fy_invalid;
	mcp->skills = fy_seq_empty;
	mcp->skills_config = fy_invalid;
	mcp->channel_config = fy_invalid;
	mcp->spawn_config = fy_invalid;
	mcp->event_relist_kinds = fy_invalid;
	mcp->event_policy = fy_invalid;
	mcp->roots = fy_invalid;
	mcp->oauth_assertion_ref = fy_invalid;
	mcp->oauth_idp_secret_ref = fy_invalid;
	mcp->oauth_idp_token_ref = fy_invalid;
}

/*
 * A line source: `lines: COMMAND` is the server `fyai source lines` of this
 * executable, which runs COMMAND through /bin/sh and sends each line as an
 * event. The other keys of the entry stay; the result lives in the
 * configuration builder.
 */
static fy_generic mcp_lines_config(struct fyai_mcp *mc, const char *name,
				   fy_generic config)
{
	struct fy_generic_builder *gb = mc->cfg->gb;
	fy_generic args, schema, v, ptr;
	const char *s;
	char exe[PATH_MAX];
	ssize_t n;

	n = fyai_host_executable(exe, sizeof(exe));
	fyai_diag_check(mc->diag, n > 0 && (size_t)n < sizeof(exe), err,
			 "line source '%s': cannot name the fyai executable",
			 name);
	exe[n] = '\0';
	args = fy_sequence(gb, "source", "lines");
	v = fy_get(config, "kind", fy_invalid);
	if (fy_is_string(v))
		args = fy_append(gb, args, "--kind", v);
	if (fy_get(config, "json", false))
		args = fy_append(gb, args, "--json");
	schema = fy_get(config, "schema", fy_invalid);
	if (fy_is_string(schema))
		args = fy_append(gb, args, "--schema", schema);
	else if (fy_is_mapping(schema) || fy_is_bool(schema)) {
		s = emit_json_string(gb, schema);
		fyai_diag_check(mc->diag, s, err,
				"line source '%s': cannot write its schema", name);
		args = fy_append(gb, args, "--schema-json", s);
	} else
		fyai_diag_check(mc->diag, fy_is_invalid(schema), err,
				"line source '%s': schema is a schema or a file",
				name);
	fyai_diag_check(mc->diag, fy_is_invalid(fy_get(config, "cursor_file",
			fy_invalid)), err, "line source '%s': cursor_file is "
			"gone: fyai keeps the cursor of the events it published",
			name);
	v = fy_get(config, "conversation", fy_invalid);
	if (fy_is_string(v))
		v = fy_sequence(gb, v);
	if (fy_is_sequence(v))
		fy_foreach(ptr, v)
			args = fy_append(gb, args, "--conversation", ptr);
	args = fy_append(gb, args, "--", "/bin/sh", "-c",
			 fy_get(config, "lines", fy_invalid));
	fyai_diag_check(mc->diag, fy_is_sequence(args), err,
			"line source '%s': cannot make its command", name);
	/* What a line source is not: the entry of another server. */
	config = fy_disassoc(gb, config, "lines", "kind", "json", "schema",
			     "cursor_file", "conversation", "endpoint");
	config = fy_assoc(gb, config, "transport", "stdio", "command", exe,
			  "args", args, "events", true);
	fyai_diag_check(mc->diag, fy_is_mapping(config), err,
			"line source '%s': cannot make its configuration", name);
	return config;
err:
	return fy_invalid;
}

static int mcp_create_server(struct fyai_mcp *mc, const char *server_name,
			     fy_generic config)
{
	struct fyai_mcp_ctx *mcp = NULL, **tail, *prev;
	enum mcp_auth_mode auth_mode;
	fy_generic auth_ref, auth;
	const char *endpoint, *protocol, *token, *transport, *command;
	bool enabled;
	long long window, hb;
	int rc;

	enabled = fy_get(config, "enabled", true);
	if (!enabled)
		return 0;

	fyai_diag_check(mc->diag, mcp_server_name_valid(server_name), err_out,
			 "invalid MCP server name '%s'", server_name);
	if (fy_is_valid(fy_get(config, "lines", fy_invalid))) {
		fyai_diag_check(mc->diag,
				fy_is_string(fy_get(config, "lines", fy_invalid)) &&
				!fy_is_valid(fy_get(config, "command", fy_invalid)),
				err_out, "line source '%s': lines is a command, "
				"and takes the place of command", server_name);
		config = mcp_lines_config(mc, server_name, config);
		if (fy_is_invalid(config))
			goto err_out;	/* mcp_lines_config() says why */
	}
	command = fy_get(config, "command", "");
	transport = fy_get(config, "transport", *command ? "stdio" :
						       "streamable-http");
	fyai_diag_check(mc->diag, !strcmp(transport, "stdio") ||
			 !strcmp(transport, "streamable-http") ||
			 !strcmp(transport, "http"), err_out,
			 "MCP server '%s' has unknown transport '%s'",
			 server_name, transport);
	endpoint = fy_get(config, "endpoint", "");
	fyai_diag_check(mc->diag, !strcmp(transport, "stdio") || *endpoint, err_out,
			 "MCP HTTP server '%s' has no endpoint", server_name);
	rc = mcp_server_auth_mode(mc, config, &auth_mode);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP server '%s' has invalid auth configuration",
			 server_name);
	fyai_diag_check(mc->diag, strcmp(transport, "stdio") ||
			 auth_mode == MCP_AUTH_BEARER, err_out,
			 "MCP stdio server '%s' cannot use OAuth",
			 server_name);
	protocol = fy_get(config, "protocol_version",
			  mc->cfg->mcp_protocol_version);
	auth_ref = fy_get(config, "auth_token", fy_invalid);
	auth = fy_get(config, "auth", fy_invalid);
	token = !strcmp(transport, "stdio") ||
		auth_mode == MCP_AUTH_OAUTH ? NULL :
		mcp_server_auth_token(mc, config);
	fyai_diag_check(mc->diag, !strcmp(transport, "stdio") ||
			 auth_mode == MCP_AUTH_OAUTH ||
			 fy_is_invalid(auth_ref) || token ||
			 fy_equal(fy_get(auth_ref, "type"), "auto"), err_out,
			 "MCP server '%s' could not resolve auth token", server_name);

	mcp = calloc(1, sizeof(*mcp));
	fyai_diag_check(mc->diag, mcp, err_out,
			 "MCP server '%s' could not allocate context", server_name);
	mcp->owner = mc;
	fyai_evcore_init(&mcp->ev, &mcp_ev_ops, mc);
	mcp_ctx_init_generics(mcp);
	mcp->state = MCP_SRV_CONNECTING;
	mcp->pid = -1;
	mcp->stdin_fd = -1;
	mcp->stdout_fd = -1;
	mcp->transport = !strcmp(transport, "stdio") ? MCP_TRANSPORT_STDIO :
		MCP_TRANSPORT_HTTP;
	mcp->auth_mode = auth_mode;
	mcp->oauth_allow_browser = auth_mode == MCP_AUTH_OAUTH &&
		fy_get(auth, "allow_browser", false);
	mcp->name = fy_gb_intern_string(mc->cfg->gb, server_name);
	if (*endpoint)
		mcp->endpoint = fy_gb_intern_string(mc->cfg->gb, endpoint);
	mcp->protocol_version = fy_gb_intern_string(mc->cfg->gb,
						 protocol);
	mcp->legacy_version = mcp->protocol_version;
	mcp->tasks_enabled = fy_get(config, "tasks", true);
	mcp->skills_config = fy_gb_internalize(mc->cfg->gb,
		fy_get(config, "skills", fy_value(mc->cfg->gb, true)));
	mcp->roots = fy_get(config, "roots", fy_invalid);
	fyai_diag_check(mc->diag, fy_is_invalid(mcp->roots) ||
			fy_is_sequence(mcp->roots), err_out,
			"MCP server '%s': roots must be a sequence of paths",
			server_name);
	mcp->roots = fy_is_sequence(mcp->roots) ?
		fy_gb_internalize(mc->cfg->gb, mcp->roots) : fy_invalid;
	protocol = fy_get(config, "protocol", mc->cfg->mcp_protocol);
	rc = mcp_proto_mode_parse(protocol, &mcp->proto_mode) ? 0 : -1;
	fyai_diag_check(mc->diag, !rc, err_out,
			"MCP server '%s': protocol must be auto, modern or "
			"legacy, not '%s'", server_name, protocol);
	if (mcp->proto_mode == MCP_PROTO_LEGACY)
		mcp->era = MCP_ERA_LEGACY;
	rc = token ? mcp_oauth_bearer_set(mcp, token) : 0;
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP server '%s' could not keep its token", server_name);
	rc = auth_mode == MCP_AUTH_OAUTH ?
		mcp_oauth_configure_client(mc, mcp, auth) : 0;
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP server '%s' has invalid OAuth client",
			 server_name);
	mcp->timeout = fy_get(config, "timeout", mc->cfg->mcp_timeout);
	if (mcp->timeout <= 0)
		mcp->timeout = mc->cfg->mcp_timeout;
	/* Not the all-zero word: that is an empty sequence. */
	mcp->ev.kinds = fy_map_empty;
	mcp->events_wanted = fy_get(config, "events", false);
	mcp_channel_configure(mcp, config);
	mcp->outcomes_wanted = fy_get(config, "event_outcomes", true);
	window = fy_get(config, "event_window", (long long)FYAI_EVCORE_CREDITS);
	mcp->ev.window = window < 2 ? FYAI_EVCORE_CREDITS : (unsigned int)window;
	mcp->ev.credits = mcp->ev.window;
	mcp->event_policy = fy_gb_internalize(mc->cfg->gb,
		fy_get(config, "event_policy", fy_map_empty));
	hb = fy_get(config, "heartbeat", 0LL);
	mcp->heartbeat_s = hb > 0 ? hb : 0;
	mcp->by_model = fy_get(config, "_fyai_by_model", false);
	rc = fyai_evcore_policy(&mcp->ev, config);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP server '%s' has an invalid event route",
			 server_name);
	/* A channel that names no sender cannot say whom it speaks for. */
	if (mcp_channel_configured(mcp->channel) &&
	    fy_is_invalid(fy_get(mcp->channel_config, "principal",
				 fy_invalid)) &&
	    fy_is_invalid(fy_get(config, "trust", fy_invalid)))
		mcp->ev.trust = "anyone";

	if (mcp->transport == MCP_TRANSPORT_HTTP)
		mcp->curl = curl_easy_init();
	/* Reserve SIGALRM for the watchdog. */
	curl_easy_setopt(mcp->curl, CURLOPT_NOSIGNAL, 1L);


	fyai_diag_check(mc->diag, mcp->name && mcp->protocol_version &&
			 (!token || mcp->oauth_bearer) &&
			 (mcp->transport != MCP_TRANSPORT_HTTP ||
			  (mcp->endpoint && mcp->curl)), err_out,
			 "MCP server '%s' could not initialize context", server_name);

	rc = mcp->transport == MCP_TRANSPORT_STDIO ?
		mcp_stdio_spawn(mc, mcp, config) : 0;
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP stdio server '%s' could not start", server_name);

	if (mcp->transport == MCP_TRANSPORT_STDIO) {
		/* A configured source starts again when its process ends. */
		if (mcp->events_wanted && !mcp->by_model) {
			mcp->spawn_config = fy_gb_internalize(mc->cfg->gb, config);
			fyai_diag_check(mc->diag, fy_is_mapping(mcp->spawn_config),
					err_out, "MCP server '%s' could not keep "
					"its configuration", server_name);
		}
		mcp->conn = mcp_stdio_conn(mc, mcp);
	} else {
		struct jsonrpc_http_hooks hooks = {
			.userdata = mcp,
			.user_agent = mcp_http_user_agent,
			.add_headers = mcp_http_add_headers,
			.response_header = mcp_http_response_header,
			.retry = mcp_http_retry,
		};
		mcp->conn = jsonrpc_conn_http(fyai_jsonrpc_cfg(fyai_mcp_state_ctx(mc)), mc->link->pump,
				mcp->endpoint, mcp->timeout,
				mcp->name, "mcp", &hooks);
		/* A server can send messages within its answers too. */
		if (mcp->conn)
			(void)jsonrpc_conn_serve(mcp->conn, mcp_serve, mcp);
		if (mcp->conn && mcp->era == MCP_ERA_LEGACY) {
			jsonrpc_conn_cancel_post(mcp->conn, true);
			jsonrpc_conn_resume(mcp->conn, true);
		}
	}
	fyai_diag_check(mc->diag, mcp->conn, err_out,
			 "MCP server '%s' could not create connection",
			 server_name);

	tail = &mc->conns;
	while (*tail)
		tail = &(*tail)->next;
	*tail = mcp;

	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
			"event", "connect", "server", mcp->name,
			"transport", mcp->transport == MCP_TRANSPORT_HTTP ?
				"streamable-http" :
				mcp_transport_name(mcp->transport)));

	return 0;

err_out:
	if (!mcp)
		return -1;
	if (mc->conns == mcp)
		mc->conns = mcp->next;
	else {
		for (prev = mc->conns; prev && prev->next != mcp;
		     prev = prev->next)
			;
		if (prev)
			prev->next = mcp->next;
	}
	mcp_events_release(mcp);
	mcp_elicit_release(mcp);
	jsonrpc_conn_destroy(mcp->conn);
	if (mcp->curl)
		curl_easy_cleanup(mcp->curl);
	mcp_stdio_stop(mc, mcp);
	mcp_oauth_discovery_destroy(mcp->oauth_discovery);
	mcp_oauth_refresh_release(mcp);
	free(mcp->oauth_resource_metadata);
	free(mcp->oauth_scope_hint);
	free(mcp->oauth_stepup);
	mcp_oauth_secret_free(&mcp->oauth_client_secret);
	mcp_oauth_secret_free(&mcp->oauth_access_token);
	mcp_oauth_secret_free(&mcp->oauth_refresh_token);
	mcp_oauth_secret_free(&mcp->oauth_bearer);
	mcp_oauth_keys_free(mcp);
	mcp_channel_destroy(mcp->channel);
	free(mcp);
	return -1;
}

/* True once every configured server has settled (READY or FAILED). */
bool fyai_mcp_settled(struct fyai_mcp *mc)
{
	struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (mcp->state == MCP_SRV_CONNECTING)
			return false;
	return true;
}

/* Fold every ready server's discovered tools into mc->tools, in
 * configuration order (mc->conns is built in that order). */
void fyai_mcp_publish_tools(struct fyai_ctx *ctx)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic out = fy_seq_empty;

	for (mcp = ctx->mcp->conns; mcp; mcp = mcp->next)
		if (mcp->state == MCP_SRV_READY && !mcp->removed &&
		    fy_is_valid(mcp->tools))
			out = fy_concat(ctx->arena->gb, out, mcp->tools);
	ctx->mcp->tools = fy_gb_internalize(ctx->arena->gb, out);
	ctx->toolspec->spec = fy_invalid;
}

struct fyai_mcp_ctx *
mcp_find_server(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (!mcp->removed && !strcmp(mcp->name, name))
			return mcp;
	return NULL;
}

/* Find detached source @name still within its grace period, or NULL. */
struct fyai_mcp_ctx *
mcp_find_detached(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (mcp->detached && !strcmp(mcp->name, name))
			return mcp;
	return NULL;
}

/*
 * Explicit control commands supersede a browser wait, refresh, or discovery
 * started for the endpoint. In particular, an authorization server can reject
 * the redirect before calling our loopback receiver; without this cancellation
 * escape hatch the receiver would keep the endpoint busy until its timeout.
 */
static void mcp_oauth_operation_cancel(struct fyai_mcp_ctx *mcp)
{
	if (!mcp->oauth_discovery && !mcp->oauth_refresh)
		return;
	/* A login or logout supersedes a refresh: its answer is not wanted. */
	if (mcp->oauth_refresh) {
		mcp_owner(mcp)->host->refresh_abort(mcp->oauth_refresh);
		mcp->oauth_refresh = NULL;
		mcp->oauth_refresh_su = NULL;
	}
	mcp_oauth_discovery_destroy(mcp->oauth_discovery);
	mcp->recovering = false;
	mcp->oauth_force_login = false;
	mcp->oauth_force_refresh = false;
	mcp->state = MCP_SRV_FAILED;
}

/* The characters of a tool description that a row of /mcp tools shows. */
#define MCP_TOOL_DESC_CHARS	120

fy_generic fyai_mcp_tools_data(struct fyai_mcp *mc,
			       struct fy_generic_builder *gb,
			       const char *server)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic rows = fy_seq_empty, tool, ann, title, desc;
	/* Every hint at once; "!" and "ro" exclude each other. */
	char hints[sizeof("ro idem open")];
	/* A character takes at most four bytes. */
	char line[MCP_TOOL_DESC_CHARS * 4 + 1];
	const char *d, *nl;
	size_t n;

	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		if (!fy_is_sequence(mcp->tools_raw) ||
		    (server && strcmp(server, mcp->name)))
			continue;
		fy_foreach(tool, mcp->tools_raw) {
			ann = fy_get(tool, "annotations", fy_map_empty);
			title = fy_get(tool, "title", fy_invalid);
			if (!fy_is_valid(title))
				title = fy_get(ann, "title", fy_invalid);
			hints[0] = '\0';
			if (fy_get(ann, "destructiveHint", false) &&
			    !fy_get(ann, "readOnlyHint", false))
				strcat(hints, "!");
			if (fy_get(ann, "readOnlyHint", false))
				strcat(hints, hints[0] ? " ro" : "ro");
			if (fy_get(ann, "idempotentHint", false))
				strcat(hints, hints[0] ? " idem" : "idem");
			if (fy_get(ann, "openWorldHint", false))
				strcat(hints, hints[0] ? " open" : "open");
			desc = fy_get(tool, "description", fy_invalid);
			d = fy_is_string(desc) ? fy_castp(&desc, "") : "";
			nl = strchr(d, '\n');
			n = nl ? (size_t)(nl - d) : strlen(d);
			snprintf(line, sizeof(line), "%.*s", (int)n, d);
			line[fyai_utf8_prefix(line, MCP_TOOL_DESC_CHARS)] = '\0';
			rows = fy_append(gb, rows, fy_null_filtered_mapping(gb,
				"server", mcp->name,
				"tool", fy_value(gb, fy_get(tool, "name", "")),
				"title", fy_is_string(title) ? title : fy_null,
				"hints", *hints ? fy_value(gb, hints) : fy_null,
				"description", fy_value(gb, line)));
		}
	}
	return rows;
}

fy_generic fyai_mcp_status_data(struct fyai_mcp *mc,
				struct fy_generic_builder *gb)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic rows;
	const char *state;
	const char *oauth;
	long long expires_in;

	rows = fy_seq_empty;
	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		state = mcp->detached ? "detached" :
			mcp->state == MCP_SRV_READY ? "ready" :
			mcp->state == MCP_SRV_CONNECTING ?
			"connecting" : "failed";
		if (mcp->auth_mode != MCP_AUTH_OAUTH)
			oauth = mcp->auth_token ? "bearer" : "none";
		else if (mcp->oauth_discovery || mcp->oauth_refresh)
			oauth = "authorizing";
		else if (mcp->oauth_access_token)
			oauth = "authenticated";
		else
			oauth = "logged-out";
		expires_in = 0;
		if (mcp->auth_mode == MCP_AUTH_OAUTH &&
		    mcp->oauth_expires_at)
			expires_in = (long long)mcp->oauth_expires_at -
				(long long)time(NULL);
		rows = fy_append(gb, rows, fy_null_filtered_mapping(gb,
			"server", mcp->name,
			"state", state,
			"transport", mcp_transport_name(mcp->transport),
			"auth", oauth,
			"tools", (long long)(
				fy_is_valid(mcp->tools) ?
				fy_len(mcp->tools) : 0),
			"channel", mcp_channel_state_get(mcp->channel) == MCP_CHAN_ACTIVE ?
				fy_value(gb, "on") :
				mcp_channel_state_get(mcp->channel) == MCP_CHAN_OFFERED ?
				fy_value(gb, "not enabled") :
				mcp_channel_state_get(mcp->channel) == MCP_CHAN_WANTED ?
				fy_value(gb, "not offered") : fy_null,
			"expires", expires_in ?
				fy_stringf(gb, "%llds", expires_in) : fy_null,
			"endpoint", mcp->endpoint ?
				fy_value(gb, mcp->endpoint) : fy_null,
			"error", mcp->last_error ?
				fy_value(gb, mcp->last_error) : fy_null));
	}
	return rows;
}

/* The state of an event source, as the live view and `list` name it. */
static const char *mcp_source_state(const struct fyai_mcp_ctx *mcp)
{
	if (mcp->detached)
		return "detached";
	if (mcp->state == MCP_SRV_CONNECTING)
		return "starting";
	if (mcp->state == MCP_SRV_FAILED)
		return "failed";
	if (mcp->restart_timer)
		return "restarting";
	if (!mcp->conn || jsonrpc_conn_closed(mcp->conn))
		return "down";
	if (!mcp->events_supported)
		return "no-events";
	return "up";
}

static unsigned int mcp_decisions_count(const struct fyai_mcp_ctx *mcp)
{
	const struct mcp_decision *d;
	unsigned int n = 0;

	for (d = mcp->decisions; d; d = d->next)
		n++;
	return n;
}

fy_generic fyai_mcp_sources_rows(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic rows = fy_seq_empty;

	for (mcp = mc ? mc->conns : NULL; mcp; mcp = mcp->next) {
		if (!mcp->events_wanted || (mcp->removed && !mcp->detached))
			continue;
		rows = fy_append(gb, rows, fy_null_filtered_mapping(gb,
			"name", mcp->name,
			"state", mcp_source_state(mcp),
			"by", mcp->by_model ? fy_value(gb, "model") : fy_null,
			"credits", (long long)mcp->ev.credits,
			"received", (long long)mcp->ev.received,
			"delivered", (long long)mcp->ev.delivered,
			"rejected", (long long)mcp->ev.rejected,
			"resent", (long long)mcp->ev.resent,
			"dropped", (long long)mcp->ev.dropped,
			"superseded", (long long)mcp->ev.superseded,
			"paused", (long long)mcp->ev.paused,
			"expired", (long long)mcp->ev.expired,
			"waiting", mcp_channel_queued(mcp->channel) ?
				fy_value(gb, (long long)mcp_channel_queued(mcp->channel)) :
				fy_null,
			"lost", mcp_channel_lost(mcp->channel) ?
				fy_value(gb, (long long)mcp_channel_lost(mcp->channel)) :
				fy_null,
			"decided", (long long)mcp->ev.decided,
			"deciding", (long long)mcp_decisions_count(mcp),
			"kinds", (long long)(fy_is_mapping(mcp->ev.kinds) ?
					     fy_len(mcp->ev.kinds) : 0),
			"last", mcp->ev.last ?
				fy_value(gb, (const char *)mcp->ev.last) :
				fy_null));
	}
	return rows;
}

bool fyai_mcp_source_known(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;

	return mcp && mcp->events_wanted;
}

bool fyai_mcp_source_up(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp = mc ? mcp_find_server(mc, name) : NULL;

	if (!mcp || !mcp->events_wanted)
		return false;
	/* Event waits stay active while the source reconnects. */
	return mcp->state == MCP_SRV_CONNECTING || mcp->restart_timer ||
	       !strcmp(mcp_source_state(mcp), "up");
}

fy_generic fyai_mcp_live_rows(struct fyai_mcp *mc,
			      struct fy_generic_builder *gb, bool sources)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic rows = fy_seq_empty;
	const char *state, *mark, *title, *last;

	for (mcp = mc ? mc->conns : NULL; mcp; mcp = mcp->next) {
		if (mcp->removed)
			continue;
		state = mcp_source_state(mcp);
		title = fy_sprintfa("**%s** `%s`",
				    mcp->events_wanted ? "source" : "mcp",
				    mcp->name);
		if (mcp->state == MCP_SRV_CONNECTING) {
			mark = "running";
			last = "starting";
		} else if (!strcmp(state, "restarting")) {
			mark = "running";
			last = fy_sprintfa("restarting in %lld ms", mcp->restart_ms);
		} else if (!strcmp(state, "failed") || !strcmp(state, "down")) {
			mark = "failed";
			last = mcp->last_error ?
			       fy_sprintfa("%s: %s", state, mcp->last_error) :
			       state;
		} else if (mcp->events_wanted && sources) {
			/* A source that is up shows only when asked. */
			mark = "ok";
			last = fy_sprintfa("%lu in, %lu done, %lu rejected%s%s",
				mcp->ev.received, mcp->ev.delivered,
				mcp->ev.rejected,
				mcp->ev.last ? " \u00b7 " : "",
				mcp->ev.last ? mcp->ev.last : "");
		} else {
			continue;
		}
		rows = fy_append(gb, rows, fy_mapping(gb,
			"title", fy_value(gb, title),
			"mark", mark,
			"last", fy_value(gb, last),
			"quiet", !strcmp(mark, "ok") ? fy_true : fy_false));
	}
	return rows;
}

/*
 * Put the live lines of the servers in the panels store of the UI model, as
 * "mcp": the display may be the front of a remote worker, which sees the
 * model and not the connections. A source that is up is there too, marked
 * "quiet", and the display shows it when display/live_sources asks.
 */
void mcp_sources_publish(struct fyai_mcp *mc)
{
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);
	struct fy_generic_builder *gb = fyai_uimodel_begin(ctx);
	fy_generic rows;

	if (!gb)
		return;
	rows = fyai_mcp_live_rows(mc, gb, true);
	if (!fy_is_valid(rows) ||
	    fyai_uimodel_set_member(ctx, FYAI_UI_PANELS, "mcp", rows) < 0)
		fyai_warning(ctx, "mcp: cannot keep the servers for the display");
	fyai_uimodel_end(ctx);
}

int fyai_mcp_login(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp;
	char *resource;
	int rc;

	mcp = mcp_find_server(mc, name);
	fyai_diag_check(mc->diag, mcp, err_out,
			 "MCP server '%s' is not active", name);
	fyai_diag_check(mc->diag, mcp->transport == MCP_TRANSPORT_HTTP &&
			 mcp->auth_mode == MCP_AUTH_OAUTH, err_out,
			 "MCP server '%s' does not use HTTP OAuth", name);
	fyai_diag_check(mc->diag, mcp->oauth_allow_browser, err_out,
			 "MCP server '%s' needs auth.allow_browser=true",
			 name);
	fyai_diag_check(mc->diag, !mcp->startup, err_out,
			 "MCP server '%s' is starting", name);
	mcp_oauth_operation_cancel(mcp);
	if (!mcp->oauth_resource_metadata) {
		resource = mcp_oauth_resource_url(mcp->endpoint);
		fyai_diag_check(mc->diag, resource, err_out,
				 "could not derive OAuth metadata for '%s'",
				 name);
		mcp->oauth_resource_metadata = resource;
	}
	mcp->last_error = NULL;
	mcp->oauth_force_login = true;
	rc = mcp_oauth_recovery_begin(mcp);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "could not start OAuth login for '%s'", name);
	return 0;

err_out:
	return -1;
}

int fyai_mcp_logout(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp;
	const char *store_name;
	int lockfd;
	int rc;

	mcp = mcp_find_server(mc, name);
	fyai_diag_check(mc->diag, mcp, err_out,
			 "MCP server '%s' is not active", name);
	fyai_diag_check(mc->diag, mcp->auth_mode == MCP_AUTH_OAUTH, err_out,
			 "MCP server '%s' does not use OAuth", name);
	fyai_diag_check(mc->diag, !mcp->startup, err_out,
			 "MCP server '%s' is starting", name);
	mcp_oauth_operation_cancel(mcp);
	store_name = fy_sprintfa("mcp-auth-%s.json", mcp->name);
	lockfd = fyai_auth_store_lock(fyai_mcp_state_ctx(mc), true);
	fyai_diag_check(mc->diag, lockfd >= 0, err_out,
			 "could not lock OAuth store");
	rc = fyai_auth_store_delete(fyai_mcp_state_ctx(mc), store_name);
	fyai_auth_store_unlock(lockfd);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "could not remove OAuth tokens for '%s'", name);
	if (mcp->oauth_refresh_timer) {
		fyai_event_source_remove(mcp->oauth_refresh_timer);
		mcp->oauth_refresh_timer = NULL;
	}
	mcp_oauth_secret_free(&mcp->oauth_access_token);
	mcp_oauth_secret_free(&mcp->oauth_refresh_token);
	/*
	 * A dynamically registered client is bound to the exact ephemeral
	 * loopback redirect used during registration. The next login opens a new
	 * receiver, so it must register a new client for that redirect instead
	 * of reusing the now-stale in-memory client ID. Configured clients use a
	 * stable redirect and remain intact.
	 */
	if (!mcp->oauth_client_configured) {
		mcp->oauth_client_id = NULL;
		mcp_oauth_secret_free(&mcp->oauth_client_secret);
	}
	mcp->oauth_expires_at = 0;
	mcp->auth_token = NULL;
	mcp_oauth_secret_free(&mcp->oauth_bearer);
	mcp_oauth_keys_free(mcp);
	mcp->oauth_force_login = false;
	mcp->oauth_force_refresh = false;
	return 0;

err_out:
	return -1;
}

/*
 * Create and connect every configured server, then submit its startup
 * handshake. The servers initialize concurrently; a server that cannot even be
 * created is warned and skipped (degrade gracefully). This does not wait -
 * callers observe fyai_mcp_settled() and then fyai_mcp_publish_tools().
 */
int fyai_mcp_start(struct fyai_mcp *mc)
{
	fy_generic servers = mc->cfg->mcp_servers;
	struct fy_generic_builder *gb;
	fy_generic key, config, v;
	struct fyai_mcp_ctx *mcp;
	const char *name;

	fyai_mcp_cleanup(mc);
	mc->tools = fy_invalid;
	mc->active_tools = fy_invalid;

	if (fy_is_mapping(servers) && fy_len(servers)) {
		fy_foreach(key, servers) {
			name = fy_castp(&key, "");
			config = fy_get(servers, key, fy_invalid);
			if (!fy_is_mapping(config)) {
				fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s' configuration "
					     "is not a mapping; skipped", name);
				continue;
			}
			/*
			 * Skip servers overridden by the worker controller
			 * (--mcp-config).
			 */
			if (fy_is_valid(fy_get(mc->cfg->mcp_controller, name,
					       fy_invalid)))
				continue;
			/*
			 * Attached sources are not spawned; the generator
			 * connects in and the config entry supplies routing
			 * and policy.
			 */
			if (fy_get(config, "attach", false))
				continue;
			/*
			 * A channel server takes messages for one reader: a
			 * second process of it, such as one of a sub-agent,
			 * takes them from the session.
			 */
			v = fy_get(config, "channel", fy_invalid);
			if ((fy_is_mapping(v) || fy_equal(v, true)) &&
			    fyai_agent_delegated(fyai_mcp_state_ctx(mc)))
				continue;
			(void)mcp_create_server(mc, name, config);
		}
	} else if (mc->cfg->mcp_endpoint && *mc->cfg->mcp_endpoint) {
		gb = fyai_transient_get(mc->transient);
		if (!gb) {
			fyai_diag_type(mc->diag, FYAIET_ERROR, "could not acquire transient storage");
			return -1;
		}
		config = fy_mapping(gb,
			"endpoint", mc->cfg->mcp_endpoint,
			"protocol_version", mc->cfg->mcp_protocol_version,
			"timeout", mc->cfg->mcp_timeout);
		(void)mcp_create_server(mc, "default", config);
	} else {
		fyai_diag_type(mc->diag, FYAIET_ERROR, "MCP is enabled but no servers are configured");
		return -1;
	}

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		mcp_startup_begin(mcp);
	return 0;
}

/*
 * Build a --mcp-config JSON string exposing this session's active event
 * sources to a conversation member's controller. Skips sources with non-plain
 * names. Returns a heap-allocated string (caller frees), or NULL if none.
 */
char *fyai_mcp_source_config(const struct fyai_mcp *mc)
{
	const struct fyai_mcp_ctx *mcp;
	const char *p;
	char *out = NULL, *grown;
	size_t len = 0, cap;

	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		/*
		 * Exclude removed or detached sources so a reattached source
		 * with the same name does not produce duplicate entries.
		 */
		if (!mcp->events_wanted || mcp->removed || !mcp->name ||
		    !*mcp->name)
			continue;
		for (p = mcp->name; *p; p++)
			if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-')
				break;
		if (*p)
			continue;
		cap = len + strlen(mcp->name) + 48;
		grown = realloc(out, cap);
		if (!grown) {
			free(out);
			return NULL;
		}
		out = grown;
		if (!len)
			len = snprintf(out, cap, "{\"mcpServers\":{");
		len += snprintf(out + len, cap - len,
				"%s\"%s\":{\"type\":\"sdk\"}",
				out[len - 1] == '{' ? "" : ",", mcp->name);
	}
	if (!out)
		return NULL;
	strcpy(out + len, "}}");
	return out;
}

bool fyai_mcp_has_server(struct fyai_mcp *mc, const char *name)
{
	return mcp_find_server(mc, name) != NULL;
}

bool fyai_mcp_is_source(struct fyai_mcp *mc, const char *name)
{
	const struct fyai_mcp_ctx *mcp = mcp_find_server(mc, name);

	return mcp && mcp->events_wanted;
}

int fyai_mcp_event_inject(struct fyai_mcp *mc, const char *name,
			  const char *kind, const char *id, fy_generic data,
			  const char **idp)
{
	struct fyai_mcp_ctx *mcp = mcp_find_server(mc, name);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	unsigned long rejected;
	char made[48];
	int rc;

	fyai_diag_check(mc->diag, mcp && mcp->ev.listed, err,
			 "mcp: '%s' is no event source that runs", name);
	fyai_diag_check(mc->diag, gb, err, "mcp: cannot make the event");
	if (!id) {
		snprintf(made, sizeof(made), "manual-%lu-%ld",
			 mcp->ev.received + mcp->ev.rejected + 1,
			 (long)time(NULL));
		id = made;
	}
	fyai_diag_check(mc->diag, !fyai_evcore_seen(&mcp->ev, id), err,
			 "mcp: '%s' has an event '%s' already", name, id);
	rc = fyai_evcore_manual_add(&mcp->ev, id);
	fyai_diag_check(mc->diag, rc != -1, err,
			 "mcp: %d events that you made wait already",
			 FYAI_EVCORE_MANUAL);
	fyai_diag_check(mc->diag, !rc, err, "mcp: cannot keep the event");
	rejected = mcp->ev.rejected;
	fyai_evcore_receive(&mcp->ev, gb, fy_mapping(gb, "kind", kind, "id", id,
					      "data", data));
	fyai_diag_check(mc->diag, mcp->ev.rejected == rejected, err,
			 "mcp: the event was rejected");
	*idp = fy_gb_intern_string(gb, id);
	return 0;
err:
	return -1;
}

bool fyai_mcp_has_sources(const struct fyai_mcp *mc)
{
	const struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (mcp->events_wanted)
			return true;
	return false;
}

/*
 * Return the tool list for server @name in MCP wire format: unprefixed tool
 * names with kind-bound parameters replaced by the `event` parameter, matching
 * the model-facing schema.
 */
fy_generic fyai_mcp_server_tools(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb, const char *name)
{
	char prefix[128];
	fy_generic out = fy_seq_empty, tool, fn, gname;
	const char *full;
	size_t plen;

	plen = snprintf(prefix, sizeof(prefix), MCP_PREFIX "%s__", name);
	if (plen >= sizeof(prefix))
		return out;
	fy_foreach(tool, fyai_mcp_tools(mc)) {
		fn = fy_get(tool, "function", fy_invalid);
		gname = fy_get(fn, "name", fy_invalid);
		full = fy_is_string(gname) ? fy_castp(&gname, "") : "";
		if (strncmp(full, prefix, plen))
			continue;
		out = fy_append(gb, out, fy_mapping(gb,
			"name", full + plen,
			"description", fy_get(fn, "description", ""),
			"inputSchema", fy_get(fn, "parameters",
					      fy_mapping("type", "object"))));
	}
	return out;
}

int fyai_mcp_add(struct fyai_mcp *mc, const char *name, fy_generic config)
{
	struct fyai_mcp_ctx *mcp;
	int rc;

	fyai_diag_check(mc->diag, !mcp_find_server(mc, name), err,
			 "MCP server '%s' exists already", name);
	rc = mcp_create_server(mc, name, config);
	if (rc)		/* mcp_create_server() says why */
		goto err;
	mcp = mcp_find_server(mc, name);
	fyai_diag_check(mc->diag, mcp, err, "MCP server '%s' did not start", name);
	mc->invocation = true;
	mcp_startup_begin(mcp);
	return 0;
err:
	return -1;
}

int fyai_mcp_add_tunnel(struct fyai_mcp *mc, const char *name,
			int (*send)(void *userdata, fy_generic frame),
			void *userdata, struct jsonrpc_conn **connp)
{
	struct fyai_mcp_ctx *mcp, **tail;

	*connp = NULL;
	fyai_diag_check(mc->diag, mcp_server_name_valid(name), err,
			 "invalid MCP server name '%s'", name);
	fyai_diag_check(mc->diag, !mcp_find_server(mc, name), err,
			 "MCP server '%s' exists already", name);
	mcp = calloc(1, sizeof(*mcp));
	fyai_diag_check(mc->diag, mcp, err,
			 "MCP server '%s' could not allocate context", name);
	mcp->owner = mc;
	fyai_evcore_init(&mcp->ev, &mcp_ev_ops, mc);
	mcp_ctx_init_generics(mcp);
	mcp->state = MCP_SRV_CONNECTING;
	mcp->pid = -1;
	mcp->stdin_fd = -1;
	mcp->stdout_fd = -1;
	mcp->transport = MCP_TRANSPORT_TUNNEL;
	mcp->auth_mode = MCP_AUTH_BEARER;
	mcp->name = fy_gb_intern_string(mc->cfg->gb, name);
	mcp->protocol_version = fy_gb_intern_string(mc->cfg->gb,
					mc->cfg->mcp_protocol_version);
	/* The servers that fyai hosts speak the legacy era only, for now. */
	mcp->legacy_version = mcp->protocol_version;
	mcp->proto_mode = MCP_PROTO_LEGACY;
	mcp->era = MCP_ERA_LEGACY;
	mcp->timeout = mc->cfg->mcp_timeout;
	mcp->conn = mcp->name ? jsonrpc_conn_tunnel(fyai_jsonrpc_cfg(fyai_mcp_state_ctx(mc)), mcp->timeout,
					mcp->name, "mcp", send, userdata) : NULL;
	if (!mcp->conn || !mcp->protocol_version) {
		fyai_diag_type(mc->diag, FYAIET_ERROR, "MCP server '%s' could not create connection",
			   name);
		jsonrpc_conn_destroy(mcp->conn);
		mcp_channel_destroy(mcp->channel);
		free(mcp);
		goto err;
	}
	jsonrpc_conn_cancel_notify(mcp->conn, true);
	tail = &mc->conns;
	while (*tail)
		tail = &(*tail)->next;
	*tail = mcp;
	mc->invocation = true;
	*connp = mcp->conn;
	mcp_startup_begin(mcp);
	return 0;
err:
	return -1;
}

/*
 * Synchronous compatibility wrapper: start every server, pump the shared loop
 * until all have settled, then publish their tools. A live catalogue is reused.
 */
int fyai_mcp_refresh(struct fyai_mcp *mc)
{
	struct fyai_event_loop *el;

	if (mc->conns && fy_is_valid(mc->tools)) {
		if (mc->cfg->mcp_logging)
			(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
				"event", "reuse", "tools",
				(long long)fy_len(mc->tools)));
		return 0;
	}
	if (fyai_mcp_start(mc))
		return -1;
	el = fyai_loop_get(mc->loop);
	while (el && !fyai_mcp_settled(mc)) {
		if ((mc->loop && fyai_loop_interrupted(mc->loop)) ||
		    fyai_event_loop_step(el, -1) < 0)
			break;
	}
	fyai_mcp_publish_tools(fyai_mcp_state_ctx(mc));
	return 0;
}

static void mcp_delete_complete(struct fyai_curl_transfer *xfer, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	CURLcode rc = fyai_curl_collect(xfer);
	long status = 0;

	curl_easy_getinfo(mcp->curl, CURLINFO_RESPONSE_CODE, &status);
	fyai_curl_transfer_destroy(xfer);
	mcp->del_xfer = NULL;
	/* Teardown failure is nonfatal; the server will time the session out. */
	if (rc != CURLE_OK || status < 200 || status >= 300)
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP %s session delete failed: %s (HTTP %ld)",
			     mcp->name, curl_easy_strerror(rc), status);
	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
			"event", "session_delete", "server", mcp->name,
			"http_status", status, "curl_code", (long long)rc));
	mcp->session_id = NULL;
	mcp->del_done = true;
}

/* Submit the session DELETE. Returns true if a transfer is now in flight. */
static bool mcp_delete_session_begin(struct fyai_mcp *mc,
				     struct fyai_mcp_ctx *mcp)
{
	char *session = NULL, *version = NULL;

	if (!mcp->curl || !mcp->session_id)
		return false;

	version = make_header("MCP-Protocol-Version: ", mcp->protocol_version);
	session = make_header("Mcp-Session-Id: ", mcp->session_id);
	if (version)
		append_header(&mcp->del_headers, version);
	if (session)
		append_header(&mcp->del_headers, session);
	(void)mcp_auth_headers(mcp, "DELETE", &mcp->del_headers);
	free(version);
	free(session);
	curl_easy_setopt(mcp->curl, CURLOPT_URL, mcp->endpoint);
	curl_easy_setopt(mcp->curl, CURLOPT_HTTPHEADER, mcp->del_headers);
	curl_easy_setopt(mcp->curl, CURLOPT_CUSTOMREQUEST, "DELETE");
	curl_easy_setopt(mcp->curl, CURLOPT_POSTFIELDS, "");
	curl_easy_setopt(mcp->curl, CURLOPT_POSTFIELDSIZE, 0L);
	curl_easy_setopt(mcp->curl, CURLOPT_WRITEFUNCTION, write_response);
	curl_easy_setopt(mcp->curl, CURLOPT_WRITEDATA, &mcp->del_resp);
	curl_easy_setopt(mcp->curl, CURLOPT_HEADERFUNCTION, NULL);
	curl_easy_setopt(mcp->curl, CURLOPT_HEADERDATA, NULL);
	curl_easy_setopt(mcp->curl, CURLOPT_TIMEOUT,
			 (long)(mcp->timeout < 5 ? mcp->timeout : 5));
	mcp->del_xfer = fyai_curl_submit(mc->link->pump, mcp->curl, mcp_delete_complete,
					 mcp);
	return mcp->del_xfer != NULL;
}

static enum fyai_event_action mcp_term_complete(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;

	/* The one-shot child source is withdrawn by the event layer. */
	mcp->term_src = NULL;
	mcp->pid = -1;
	mcp->term_done = true;
	return FYAIEA_CONTINUE;
}

/* Begin a server's asynchronous teardown: session DELETE for HTTP, the
 * SIGTERM->SIGKILL child ladder for stdio. Both are optional; whichever is not
 * needed is marked done immediately. */
void mcp_teardown_begin(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp)
{
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);
	int status;

	mcp->del_done = !mcp_delete_session_begin(mc, mcp);

	if (mcp->stdin_fd >= 0) {
		close(mcp->stdin_fd);
		mcp->stdin_fd = -1;
	}
	if (mcp->stdout_fd >= 0) {
		close(mcp->stdout_fd);
		mcp->stdout_fd = -1;
	}
	mcp->term_done = true;
	if (mcp->pid <= 0)
		return;
	assert(el);
	/* The child leads its own group; stop the descendants with it. */
	if (!fyai_event_add_child_terminate_group(el, mcp->pid, 1000, 500,
							mcp_term_complete, mcp,
							&mcp->term_src)) {
		mcp->term_done = false;
		return;
	}
	/*
	 * Registration failure is exceptional, but teardown must still remain
	 * nonblocking. Kill now and make one final attempt to register a plain
	 * child source whose only job is reaping.
	 */
	(void)fyai_kill_group(mcp->pid, SIGKILL);
	if (!fyai_event_add_child(el, mcp->pid, mcp_term_complete,
					mcp, &mcp->term_src)) {
		mcp->term_done = false;
		return;
	}
	fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP %s child could not be watched for shutdown",
		     mcp->name);
	while (waitpid(mcp->pid, &status, 0) < 0 && errno == EINTR)
		;
	mcp->pid = -1;
}

static bool mcp_teardown_settled(const struct fyai_mcp *mc)
{
	const struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (!mcp->del_done || !mcp->term_done)
			return false;
	return true;
}

/* Shut the server down: close its pipes so it sees EOF and leaves on its own,
 * then escalate through SIGTERM to SIGKILL if it does not. */
static void mcp_stdio_stop(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp)
{
	struct fyai_event_loop *el;
	int status;

	if (mcp->stdin_fd >= 0) {
		close(mcp->stdin_fd);
		mcp->stdin_fd = -1;
	}
	if (mcp->stdout_fd >= 0) {
		close(mcp->stdout_fd);
		mcp->stdout_fd = -1;
	}
	if (mcp->pid <= 0)
		return;

	el = fyai_loop_get(mc->loop);
	assert(el);
	if (fyai_event_child_terminate_group(el, mcp->pid, 1000, 500, NULL)) {
		/* Termination failed; reap the child directly. */
		fyai_kill_group(mcp->pid, SIGKILL);
		while (waitpid(mcp->pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	mcp->pid = -1;
}

int fyai_mcp_stop(struct fyai_mcp *mc)
{
	struct fyai_mcp_ctx *mcp;

	if (!mc || !mc->conns)
		return 0;
	if (mc->stopping)
		return 0;
	mc->stopping = true;

	/* Cancel any in-flight startup, then fire every server's teardown so
	 * they drain concurrently. */
	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		if (mcp->restart_timer) {
			fyai_event_source_remove(mcp->restart_timer);
			mcp->restart_timer = NULL;
		}
		if (mcp->grace_timer) {
			fyai_event_source_remove(mcp->grace_timer);
			mcp->grace_timer = NULL;
		}
		if (mcp->oauth_refresh_timer) {
			fyai_event_source_remove(mcp->oauth_refresh_timer);
			mcp->oauth_refresh_timer = NULL;
		}
		mcp_oauth_discovery_destroy(mcp->oauth_discovery);
		mcp_oauth_refresh_release(mcp);
		if (mcp->startup) {
			struct mcp_startup *su = mcp->startup;

			if (su->timer)
				fyai_event_source_remove(su->timer);
			jsonrpc_request_destroy(su->req);
			free(su->cursor);
			free(su);
			mcp->startup = NULL;
		}
		mcp_teardown_begin(mc, mcp);
	}
	return 0;
}

bool fyai_mcp_stop_done(const struct fyai_mcp *mc)
{
	return !mc || !mc->conns ||
	       (mc->stopping &&
		mcp_teardown_settled(mc));
}

void fyai_mcp_stop_finish(struct fyai_mcp *mc)
{
	struct fyai_mcp_ctx *mcp, *next;

	if (!mc || !fyai_mcp_stop_done(mc))
		return;
	for (mcp = mc->conns; mcp; mcp = next) {
		next = mcp->next;
		if (mc->cfg->mcp_logging)
			(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
				"event", "disconnect", "server", mcp->name));
		curl_slist_free_all(mcp->del_headers);
		free(mcp->del_resp.data);
		mcp_events_release(mcp);
		jsonrpc_conn_destroy(mcp->conn);
		if (mcp->curl)
			curl_easy_cleanup(mcp->curl);
		free(mcp->oauth_resource_metadata);
		free(mcp->oauth_scope_hint);
		free(mcp->oauth_stepup);
		mcp_oauth_secret_free(&mcp->oauth_client_secret);
		mcp_oauth_secret_free(&mcp->oauth_access_token);
		mcp_oauth_secret_free(&mcp->oauth_refresh_token);
		mcp_oauth_secret_free(&mcp->oauth_bearer);
		mcp_oauth_keys_free(mcp);
		mcp_channel_destroy(mcp->channel);
		free(mcp);
	}
	mc->conns = NULL;
	mc->stopping = false;
}

void fyai_mcp_cleanup(struct fyai_mcp *mc)
{
	struct fyai_event_loop *el;
	int rc;

	if (!mc || !mc->conns)
		return;
	if (fyai_mcp_stop(mc))
		return;
	el = fyai_loop_get(mc->loop);
	while (el && !fyai_mcp_stop_done(mc)) {
		rc = fyai_event_loop_step(el, -1);
		if (rc < 0)
			return;
	}
	fyai_mcp_stop_finish(mc);
}

void fyai_mcp_set_host(struct fyai_mcp *mcp, const struct fyai_mcp_host *host,
		       void *data)
{
	mcp->host = host;
	mcp->host_data = data;
}

void fyai_mcp_state_init(struct fyai_mcp *mcp, struct fyai_loop *loop,
			 struct fyai_cred *cred, struct fyai_transient *transient,
			 struct fyai_cfg *cfg, struct fyai_arena *arena,
			 struct fyai_link *link, struct fyai_diag *diag)
{
	memset(mcp, 0, sizeof(*mcp));
	mcp->loop = loop;
	mcp->cred = cred;
	mcp->transient = transient;
	mcp->cfg = cfg;
	mcp->arena = arena;
	mcp->link = link;
	mcp->diag = diag;
	/* Not the all-zero word: that is an empty sequence. */
	mcp->tools = fy_invalid;
	mcp->active_tools = fy_invalid;
}
