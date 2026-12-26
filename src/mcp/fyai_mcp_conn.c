/*
 * fyai_mcp_conn.c - transports, protocol revisions and the startup of a connection
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/*
 * A configured source over stdio whose process ends starts again: first
 * after this wait, which doubles each time up to the most. A source that
 * stayed up this long starts again at the first wait.
 */
#define MCP_RESTART_FIRST_MS	500
#define MCP_RESTART_MAX_MS	30000
#define MCP_RESTART_STABLE_MS	30000
#define MCP_STARTUP_RETRIES 3
#define MCP_INSTRUCTIONS_MAX 4096

static void mcp_startup_step(struct mcp_startup *su);
static void mcp_source_closed(void *data);
static enum fyai_event_action mcp_source_restart(const struct fyai_event *ev);

const char *mcp_http_user_agent(void *userdata)
{
	return mcp_owner(userdata)->link->user_agent;
}

/* True when @s is an HTTP token: the name of an x-mcp-header. */
static bool mcp_header_token(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr("!#$%&'*+-.^_`|~", *s))
			return false;
	return true;
}

static bool mcp_header_primitive(fy_generic type)
{
	const char *t = fy_is_string(type) ? fy_castp(&type, "") : "";

	/* A number is not: it has no one text form. */
	return !strcmp(t, "string") || !strcmp(t, "integer") ||
	       !strcmp(t, "boolean");
}

/*
 * The x-mcp-header annotations of a tool must name a token, once each
 * (without regard to case), on a property of a primitive type. A tool
 * that breaks this is not offered.
 */
static bool mcp_tool_headers_valid(fy_generic tool)
{
	fy_generic props = fy_get(fy_get(tool, "inputSchema", fy_map_empty),
				  "properties", fy_map_empty);
	fy_generic key, prop, h;
	char names[32][64];
	const char *n;
	size_t count = 0, i;

	fy_foreach_key_value(key, prop, props) {
		h = fy_get(prop, "x-mcp-header", fy_invalid);
		if (!fy_is_valid(h))
			continue;
		n = fy_is_string(h) ? fy_castp(&h, "") : "";
		if (!mcp_header_token(n) ||
		    !mcp_header_primitive(fy_get(prop, "type", fy_invalid)) ||
		    count == 32 || strlen(n) >= sizeof(names[0]))
			return false;
		for (i = 0; i < count; i++)
			if (!strcasecmp(names[i], n))
				return false;
		snprintf(names[count++], sizeof(names[0]), "%s", n);
	}
	return true;
}

/*
 * The text of an argument for a header, or NULL when it is not primitive. A
 * string is taken whole; anything else has the text that the JSON body has.
 */
static const char *mcp_header_value(struct fy_generic_builder *gb,
				    fy_generic v)
{
	if (fy_is_string(v))
		return fy_gb_intern_string(gb, fy_castp(&v, ""));
	if (fy_is_bool(v) || fy_is_int(v) || fy_is_float(v))
		return emit_json_string(gb, v);
	return NULL;
}

/*
 * Put the Mcp-Param header of @name and @v in @line. HTTP gives a header line
 * no maximum length and @v is an argument of any length, so the line grows. A
 * value that is not plain printable ASCII travels as =?base64?...?=.
 */
static int mcp_param_line(struct fyai_buf *line, const char *name,
			  const char *v)
{
	const char *p;
	char *b64;
	bool plain = true;
	int rc;

	for (p = v; *p; p++)
		if (*p < 0x20 || *p > 0x7e)
			plain = false;
	if (*v == ' ' || *v == '\t' ||
	    (*v && (v[strlen(v) - 1] == ' ' || v[strlen(v) - 1] == '\t')))
		plain = false;

	line->len = 0;
	/* curl leaves out "Name:", and sends an empty one for "Name;". */
	if (!*v)
		return fyai_buf_appendf(line, "Mcp-Param-%s;", name);
	if (plain)
		return fyai_buf_appendf(line, "Mcp-Param-%s: %s", name, v);
	b64 = fyai_base64_encode((const unsigned char *)v, strlen(v));
	if (!b64)
		return -1;
	rc = fyai_buf_appendf(line, "Mcp-Param-%s: =?base64?%s?=", name, b64);
	free(b64);
	return rc;
}

/* Mcp-Param-NAME headers of a tools/call, from the annotations of its tool. */
static int mcp_param_headers(struct fyai_mcp_ctx *mcp, fy_generic params,
			     struct curl_slist **headers)
{
	fy_generic tool, props, key, prop, h, args, v;
	struct fy_generic_builder *gb;
	struct fyai_buf line = { 0 };
	const char *name, *hn, *text;
	int rc = 0;

	name = fy_get(params, "name", "");
	args = fy_get(params, "arguments", fy_map_empty);
	if (!*name || !fy_is_sequence(mcp->tools_raw))
		return 0;
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	if (!gb)
		return -1;
	fy_foreach(tool, mcp->tools_raw) {
		if (strcmp(fy_get(tool, "name", ""), name))
			continue;
		props = fy_get(fy_get(tool, "inputSchema", fy_map_empty),
			       "properties", fy_map_empty);
		fy_foreach_key_value(key, prop, props) {
			h = fy_get(prop, "x-mcp-header", fy_invalid);
			v = fy_get(args, fy_castp(&key, ""), fy_invalid);
			if (!fy_is_string(h) || !fy_is_valid(v))
				continue;
			text = mcp_header_value(gb, v);
			if (!text)
				continue;
			hn = fy_castp(&h, "");
			rc = mcp_param_line(&line, hn, text);
			if (!rc)
				rc = append_header(headers, line.data);
			if (rc)
				goto out;
		}
		break;
	}
out:
	free(line.data);
	return rc;
}

/*
 * HTTP transport policy for the server's JSON-RPC connection: the MCP auth,
 * protocol and session headers, and capturing the session id the server
 * assigns. These are the "extra bits" the generic transport delegates back.
 */
/*
 * The credential headers of a request of @http_method to the server: the
 * token, and with a bound token the proof for this request.
 */
int mcp_auth_headers(struct fyai_mcp_ctx *mcp, const char *http_method,
			    struct curl_slist **headers)
{
	char *auth, *proof, *line;
	int rc;

	if (!mcp->auth_token || !*mcp->auth_token)
		return 0;
	if (mcp->oauth_token_type != MCP_TOKEN_DPOP || !mcp->dpop_key ||
	    mcp->auth_token != mcp->oauth_bearer) {
		auth = make_header("Authorization: Bearer ", mcp->auth_token);
		rc = auth ? append_header(headers, auth) : -1;
		free(auth);
		return rc;
	}
	auth = make_header("Authorization: DPoP ", mcp->auth_token);
	proof = fyai_dpop_proof(mcp->dpop_key, http_method, mcp->endpoint,
				mcp->auth_token, mcp->dpop_rs_nonce);
	line = proof ? make_header("DPoP: ", proof) : NULL;
	rc = auth && line ? append_header(headers, auth) : -1;
	if (!rc)
		rc = append_header(headers, line);
	free(auth);
	free(proof);
	free(line);
	return rc;
}

/* The server asks for a nonce in the proof: send the request again. */
bool mcp_http_retry(void *userdata, long status, const char *challenge,
			   const char *http_method, struct curl_slist **headers)
{
	struct fyai_mcp_ctx *mcp = userdata;

	return status == 401 && challenge &&
	       mcp->oauth_token_type == MCP_TOKEN_DPOP &&
	       strstr(challenge, "use_dpop_nonce") &&
	       !mcp_auth_headers(mcp, http_method, headers);
}

int mcp_http_add_headers(void *userdata,
				const char *method, fy_generic params,
				struct curl_slist **headers)
{
	struct fyai_mcp_ctx *mcp = userdata;
	char *version = NULL, *session = NULL;
	char *methodh = NULL, *nameh = NULL;
	const char *name;
	int rc;
	const char *target;

	/* The version is agreed by the answer to initialize, not before. */
	rc = 0;
	if (!method || strcmp(method, "initialize")) {
		version = make_header("MCP-Protocol-Version: ",
				      mcp->protocol_version);
		rc = version ? append_header(headers, version) : -1;
	}
	if (!rc && method && mcp->era != MCP_ERA_LEGACY) {
		/* The modern era names the method and its target in headers. */
		methodh = make_header("Mcp-Method: ", method);
		rc = methodh ? append_header(headers, methodh) : -1;
		target = fy_get(params, "taskId", "");
		target = fy_get(params, "uri", target);
		name = fy_is_mapping(params) ?
			fy_get(params, "name", target) : "";
		if (!rc && *name) {
			nameh = make_header("Mcp-Name: ", name);
			rc = nameh ? append_header(headers, nameh) : -1;
		}
		if (!rc && !strcmp(method, "tools/call"))
			rc = mcp_param_headers(mcp, params, headers);
	}
	/* A request with no JSON-RPC method is the GET of a stream. */
	if (!rc)
		rc = mcp_auth_headers(mcp, method ? "POST" : "GET", headers);
	if (!rc && mcp->session_id) {
		session = make_header("Mcp-Session-Id: ", mcp->session_id);
		rc = session ? append_header(headers, session) : -1;
	}
	free(version);
	free(session);
	free(methodh);
	free(nameh);
	return rc;
}


void mcp_http_response_header(void *userdata, const char *line,
				     size_t len)
{
	struct fyai_mcp_ctx *mcp = userdata;
	const char key[] = "mcp-session-id:";
	const char *p, *end;

	fyai_dpop_nonce_header(&mcp->dpop_rs_nonce, line, len);
	/* The modern era has no session: a session id is not kept. */
	if (mcp->era == MCP_ERA_MODERN)
		return;
	if (len < sizeof(key) - 1 || strncasecmp(line, key, sizeof(key) - 1))
		return;
	p = line + sizeof(key) - 1;
	end = line + len;
	while (p < end && isspace((unsigned char)*p))
		p++;
	while (end > p && isspace((unsigned char)end[-1]))
		end--;
	mcp->session_id = fy_gb_intern_string(mcp_owner(mcp)->cfg->gb,
			fy_sprintfa("%.*s", (int)(end - p), p));
}

/*
 * Where a startup begins: the probe, unless the era is fixed to legacy. The
 * probe asks with the modern version in the headers; a fall back to legacy
 * puts the configured version back.
 */
enum mcp_startup_phase mcp_startup_first(struct fyai_mcp_ctx *mcp)
{
	if (mcp->era == MCP_ERA_LEGACY) {
		mcp->protocol_version = mcp->legacy_version;
		return MCP_SU_INIT;
	}
	mcp->era = MCP_ERA_UNKNOWN;
	mcp->protocol_version = MCP_VERSION_MODERN;
	return MCP_SU_PROBE;
}

/* Give the live view the state of the servers; defined with the rows. */

/*
 * A legacy server over HTTP can send its requests and notifications on a GET
 * stream; a server that has none refuses it. (The events of the Events
 * extension have their own requests: see mcp_events_subscribe().)
 */
static void mcp_stream_listen(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = mcp_owner(mcp);

	if (mcp->transport != MCP_TRANSPORT_HTTP ||
	    mcp->era != MCP_ERA_LEGACY ||
	    jsonrpc_conn_listening(mcp->conn))
		return;
	if (jsonrpc_conn_listen(mcp->conn, NULL, NULL))
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' could not open its stream of "
			       "notifications", mcp->name);
}

void mcp_startup_settle(struct mcp_startup *su,
			       enum mcp_server_state state)
{
	struct fyai_mcp_ctx *mcp = su->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);

	if (su->timer) {
		fyai_event_source_remove(su->timer);
		su->timer = NULL;
	}
	if (su->req) {
		jsonrpc_request_destroy(su->req);
		su->req = NULL;
	}
	mcp->state = state;
	if (state == MCP_SRV_READY)
		mcp->last_error = NULL;
	if (state == MCP_SRV_READY) {
		mcp_stream_listen(mcp);
		mcp_subscribe(mcp);
		mcp->up_since = (long long)fyai_event_now_ms();
	}
	mcp->startup = NULL;
	free(su->cursor);
	free(su);
	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
			"event", state == MCP_SRV_READY ? "discovery" : "failed",
			"server", mcp->name, "tools",
			(long long)(fy_is_valid(mcp->tools) ?
				    fy_len(mcp->tools) : 0)));
	if (state == MCP_SRV_FAILED)
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s' is unavailable", mcp->name);
	/* The live view shows a server that starts or is down. */
	mcp_sources_publish(mc);
	if (mcp->restarts && state == MCP_SRV_READY)
		fyai_diag_type(mc->diag, FYAIET_NOTICE,
			       "source '%s' is up again", mcp->name);
	/*
	 * Sources started by the model, restarted, attached, or reached
	 * through a tunnel arrive mid-session; republish the tool catalogue so
	 * the model and conversation members see their tools.
	 */
	if ((mcp->by_model || mcp->restarts || mcp->attached ||
	     mcp->transport == MCP_TRANSPORT_TUNNEL) &&
	    state == MCP_SRV_READY) {
		fyai_mcp_publish_tools(fyai_mcp_state_ctx(mc));
		(void)fyai_request_state_apply(fyai_mcp_state_ctx(mc));
	}
	if (mcp->attached && state == MCP_SRV_READY && mc->source_ready)
		mc->source_ready(mc->source_ready_data, mcp->name);
}

static const char *mcp_startup_phase_name(enum mcp_startup_phase phase)
{
	switch (phase) {
	case MCP_SU_PROBE:
		return "server/discover";
	case MCP_SU_INIT:
		return "initialize";
	case MCP_SU_NOTIFY:
		return "initialized";
	case MCP_SU_DISCOVER:
		return "tools/list";
	case MCP_SU_EVENTS:
		return "events/list";
	case MCP_SU_SKILLS:
		return "skills/list";
	}
	return "startup";
}

/*
 * The event source: the Events extension of MCP (SEP-3415). A server that the
 * configuration lets send events declares the extension in server/discover,
 * lists its event types, and sends each event on an events/stream. fyai
 * checks the event against the payload schema of its type and queues it for
 * the model. When the turn that takes it is published, fyai stores the
 * cursor, and tells a server with the delivery extension. See
 * doc/event-sources-sdd.md.
 */

/*
 * What every request declares: the roots, and forms when a user can answer
 * them. A session without a display (a sub-agent, -p) does not declare
 * elicitation, so a server does not wait for it.
 */
static fy_generic mcp_base_capabilities(struct fyai_mcp_ctx *mcp,
					struct fy_generic_builder *gb)
{
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mcp_owner(mcp));
	fy_generic caps = fy_mapping(gb, "roots", fy_map_empty);

	if (!fyai_agent_delegated(ctx) &&
	    (fyai_ui_ask_available(ctx) ||
	     ctx->turn->answer_next < ctx->cfg->answer_count))
		caps = fy_assoc(gb, caps, "elicitation",
				fy_mapping(gb, "form", fy_map_empty,
					   "url", fy_map_empty));
	return caps;
}

/* What fyai offers in initialize: the base. Events need the modern era. */
fy_generic mcp_client_capabilities(struct fyai_mcp_ctx *mcp,
					  struct fy_generic_builder *gb)
{
	return mcp_base_capabilities(mcp, gb);
}

static enum fyai_event_action mcp_startup_retry(const struct fyai_event *ev)
{
	struct mcp_startup *su = ev->userdata;

	su->timer = NULL;
	mcp_startup_step(su);
	return FYAIEA_CONTINUE;
}

/* Bad auth, an unretryable status, or any stdio error is terminal at this stage
 * (mid-session reconnect is a later step); transient statuses retry. */
static bool mcp_startup_terminal(struct fyai_mcp_ctx *mcp, long status,
				 CURLcode code)
{
	if (mcp->transport != MCP_TRANSPORT_HTTP)
		return true;
	if (status == 401 || status == 403)
		return true;
	return !fyai_http_transient(code, status);
}

void mcp_startup_collect(struct fyai_mcp_ctx *mcp, fy_generic result)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic tools = fy_get(result, "tools", fy_seq_empty), tool;
	fy_generic dflt, fn, entry;
	const char *tool_name, *desc;

	fy_foreach(tool, tools) {
		tool_name = fy_get(tool, "name", "");
		if (!*tool_name)
			continue;
		if (mcp->era == MCP_ERA_MODERN && !mcp_tool_headers_valid(tool)) {
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': tool '%s' has an invalid "
				       "x-mcp-header and is not offered",
				       mcp->name, tool_name);
			continue;
		}
		/* Each level is built apart: a nested builder call expands to
		 * megabytes. */
		dflt = fy_mapping("type", "object");
		desc = fy_get(tool, "description", "");
		/* The instructions go with the first tool of the server. */
		if (mcp->instructions && !fy_len(mcp->tools)) {
			desc = fy_sprintfa("%s\n\n%s", desc, mcp->instructions);
		}
		fn = fy_mapping(mc->arena->gb,
			"name", fy_sprintfa(MCP_PREFIX "%s__%s", mcp->name,
					    tool_name),
			"description", desc,
			"parameters", fy_get(tool, "inputSchema", dflt));
		entry = fy_mapping(mc->arena->gb, "type", "function", "function", fn);
		mcp->tools = fy_append(mc->arena->gb, mcp->tools, entry);
		mcp->tools_raw = fy_append(mc->arena->gb,
			fy_is_sequence(mcp->tools_raw) ? mcp->tools_raw :
			fy_seq_empty, tool);
	}
}

/*
 * Events of the Events extension (SEP-3415): the server declares it in
 * server/discover. The event core takes them; the stream of each type is
 * started when the types are listed.
 */
static void mcp_events_std_negotiated(struct fyai_mcp_ctx *mcp,
				      fy_generic result)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic caps, exts, ext, delivery;

	mcp->delivery = false;
	if (!mcp->events_wanted)
		return;
	caps = fy_get(result, "capabilities", fy_map_empty);
	exts = fy_get(caps, "extensions", fy_map_empty);
	ext = fy_get(exts, MCP_EXT_EVENTS, fy_invalid);
	delivery = fy_get(exts, MCP_EXT_DELIVERY, fy_invalid);
	if (!fy_is_mapping(ext)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' is configured for events, but "
			       "it does not declare the events extension",
			       mcp->name);
		return;
	}
	mcp->delivery = fy_is_mapping(delivery);
	mcp->events_supported = true;
	/* An attached source has one cursor, which the attach answers with. */
	mcp->ev.per_kind = !mcp->attached;
	mcp->ev.listed = false;
	mcp->ev.kinds = fy_map_empty;
	mcp->ev.credits = fyai_evcore_window(&mcp->ev);
}

/* The newest modern version of @versions that fyai speaks, kept; or NULL. */
static const char *mcp_pick_modern(struct fyai_mcp *mc, fy_generic versions)
{
	fy_generic item;
	const char *v;

	if (!fy_is_sequence(versions))
		return NULL;
	fy_foreach(item, versions) {
		v = fy_castp(&item, "");
		if (mcp_modern_version_supported(v))
			return fy_gb_intern_string(mc->cfg->gb, v);
	}
	return NULL;
}

/*
 * Append @n bytes of a text of a server, with "</" written as "<\/" so that
 * it cannot close the frame that holds it. 0, or -1.
 */
int mcp_append_data_text(struct fyai_buf *b, const char *text, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (text[i] == '<' && i + 1 < n && text[i + 1] == '/') {
			if (fyai_buf_append(b, "<\\"))
				return -1;
			continue;
		}
		if (fyai_buf_append_data(b, text + i, 1))
			return -1;
	}
	return 0;
}

/*
 * Keep the instructions of a server, framed as data for the model: at most
 * MCP_INSTRUCTIONS_MAX bytes, with "</" written as "<\/" so that the text
 * cannot close its frame.
 */
static void mcp_keep_instructions(struct fyai_mcp_ctx *mcp, fy_generic result)
{
	const char *text = fy_get(result, "instructions", "");
	struct fyai_buf b = { 0 };
	size_t n = strlen(text);

	mcp->instructions = NULL;
	/* The server describes its <channel> tag: say where that is here. */
	if (mcp_channel_active(mcp->channel) &&
	    fyai_buf_appendf(&b,
		    "A message of the channel `%s` reaches you as an event "
		    "`%s/channel`. Its data is {content, meta}; the members of "
		    "meta are the attributes of the <channel> tag of the "
		    "server.\n", mcp->name, mcp->name))
		goto out;
	if (!n)
		goto keep;
	if (n > MCP_INSTRUCTIONS_MAX)
		n = MCP_INSTRUCTIONS_MAX;
	if (fyai_buf_appendf(&b, "<mcp-instructions server=\"%s\">\n",
			     mcp->name))
		goto out;
	if (mcp_append_data_text(&b, text, n))
		goto out;
	if (fyai_buf_append(&b, "\n</mcp-instructions>"))
		goto out;
keep:
	if (!b.len)
		goto out;
	mcp->instructions = fy_gb_intern_string(mcp_owner(mcp)->cfg->gb, b.data);
out:
	free(b.data);
}

/* A modern server with resources and the extension serves skills. */
static void mcp_skills_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result)
{
	fy_generic ext;
	fy_generic exts;

	exts = fy_get(result, "capabilities", fy_map_empty);
	exts = fy_get(exts, "extensions", fy_map_empty);
	ext = fy_get(exts, MCP_SKILLS_EXT, fy_invalid);
	mcp->skills = fy_seq_empty;
	mcp->skills_supported = mcp->resources_supported &&
		fy_is_mapping(ext) &&
		!fy_equal(mcp->skills_config, false);
	mcp->skills_dir_read = mcp->skills_supported &&
		fy_get(ext, "directoryRead", false);
}

/* Where the startup goes after what it listed. */
static void mcp_startup_after(struct mcp_startup *su, bool events_done)
{
	struct fyai_mcp_ctx *mcp = su->mcp;

	if (mcp_channel_active(mcp->channel))
		mcp_actions_apply(mcp);
	if (!events_done && mcp->events_supported &&
	    !mcp_channel_active(mcp->channel))
		mcp_startup_enter(su, MCP_SU_EVENTS);
	else if (mcp->skills_supported)
		mcp_startup_enter(su, MCP_SU_SKILLS);
	else
		mcp_startup_settle(su, MCP_SRV_READY);
}

static void mcp_probe_fail(struct mcp_startup *su, const char *why)
{
	mcp_set_error(su->mcp, "%s", why);
	fyai_diag_type(mcp_owner(su->mcp)->diag, FYAIET_ERROR,
		       "MCP server '%s': %s", su->mcp->name, why);
	mcp_startup_settle(su, MCP_SRV_FAILED);
}

/* The server is not modern: initialize it, unless the era is fixed. */
static void mcp_probe_fallback(struct mcp_startup *su)
{
	struct fyai_mcp_ctx *mcp = su->mcp;

	if (mcp->proto_mode == MCP_PROTO_MODERN) {
		mcp_probe_fail(su, "does not answer server/discover, and "
				   "protocol is modern");
		return;
	}
	mcp->era = MCP_ERA_LEGACY;
	jsonrpc_conn_cancel_post(mcp->conn, true);
	jsonrpc_conn_resume(mcp->conn, true);
	mcp->protocol_version = mcp->legacy_version;
	mcp_startup_enter(su, MCP_SU_INIT);
}

/* The answer to server/discover: a modern server. */
static void mcp_probe_answer(struct mcp_startup *su, fy_generic result)
{
	struct fyai_mcp_ctx *mcp = su->mcp;
	fy_generic caps, exts, tasks;
	const char *version;
	fy_generic tools;

	version = mcp_pick_modern(mcp_owner(mcp),
				  fy_get(result, "supportedVersions",
					 fy_invalid));
	if (!version) {
		/* Not a discover result: the server is not modern. */
		if (!fy_is_sequence(fy_get(result, "supportedVersions",
					   fy_invalid)))
			mcp_probe_fallback(su);
		else
			mcp_probe_fail(su, "no protocol version in common");
		return;
	}
	mcp->era = MCP_ERA_MODERN;
	mcp->protocol_version = version;
	mcp_keep_instructions(mcp, result);
	caps = fy_get(result, "capabilities", fy_map_empty);
	exts = fy_get(caps, "extensions", fy_map_empty);
	tasks = fy_get(exts, MCP_EXT_TASKS, fy_invalid);
	mcp->tasks_offered = fy_is_mapping(tasks);
	tools = fy_get(caps, "tools", fy_map_empty);
	mcp->tools_list_changed = fy_get(tools, "listChanged", false);
	mcp->resources_supported = fy_is_mapping(fy_get(caps, "resources",
							fy_invalid));
	mcp_events_std_negotiated(mcp, result);
	mcp_skills_negotiated(mcp, result);
	mcp_startup_enter(su, MCP_SU_DISCOVER);
}

/*
 * The probe failed. Returns true when this took care of it: a version
 * error (-32022) probes again with a version that both sides speak, and
 * any other answer of a server that is up means a legacy server. A refused
 * credential or a transfer that failed is not an answer: the caller's
 * rules apply.
 */
static bool mcp_probe_failed(struct mcp_startup *su, long status,
			     CURLcode code, long long ecode, fy_generic edata)
{
	struct fyai_mcp_ctx *mcp = su->mcp;
	const char *version;

	if (ecode == MCP_ERR_UNSUPPORTED_VERSION) {
		version = mcp->reprobed ? NULL : mcp_pick_modern(
			mcp_owner(mcp), fy_get(edata, "supported", fy_invalid));
		if (!version) {
			mcp_probe_fail(su, "no protocol version in common");
			return true;
		}
		mcp->reprobed = true;
		mcp->protocol_version = version;
		mcp_startup_enter(su, MCP_SU_PROBE);
		return true;
	}
	if (!su->probe_timed_out) {
		if (status == 401 || status == 403)
			return false;
		if (mcp->transport == MCP_TRANSPORT_HTTP &&
		    (code != CURLE_OK || status == 0 ||
		     fyai_http_transient(code, status)) && status < 400)
			return false;
	}
	mcp_probe_fallback(su);
	return true;
}

static enum fyai_event_action mcp_probe_timeout(const struct fyai_event *ev)
{
	struct mcp_startup *su = ev->userdata;

	su->timer = NULL;
	su->probe_timed_out = true;
	if (su->req)
		jsonrpc_request_cancel(su->req);
	return FYAIEA_CONTINUE;
}

static void mcp_startup_req_done(struct jsonrpc_request *req, void *userdata)
{
	struct mcp_startup *su = userdata;
	struct fyai_mcp_ctx *mcp = su->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	bool ok = jsonrpc_request_ok(req);
	fy_generic result = jsonrpc_request_result(req);
	long status = jsonrpc_request_http_status(req);
	CURLcode code = jsonrpc_request_curl_code(req);
	struct fyai_event_loop *el;
	const char *protocol, *cursor;
	const char *challenge;
	const char *response_body;
	long long ecode = jsonrpc_request_error_code(req);
	fy_generic edata = jsonrpc_request_error_data(req);
	struct fy_generic_builder *gb;
	fy_generic caps, tools;

	if (su->phase == MCP_SU_PROBE && su->timer) {
		fyai_event_source_remove(su->timer);
		su->timer = NULL;
	}
	challenge = jsonrpc_request_response_header(req, "WWW-Authenticate");
	response_body = jsonrpc_request_response_body(req);
	if (status == 401 && challenge) {
		free(mcp->oauth_resource_metadata);
		mcp->oauth_resource_metadata = mcp_auth_param(
			challenge, "resource_metadata");
		mcp_oauth_hint_set(mcp, mcp_auth_param(challenge, "scope"));
	}
	if (!ok) {
		if (response_body && *response_body)
			mcp_set_error(mcp, "%s failed (HTTP %ld): %.512s",
				      mcp_startup_phase_name(su->phase),
				      status, response_body);
		else
			mcp_set_error(mcp, "%s failed: %s (HTTP %ld)",
				      mcp_startup_phase_name(su->phase),
				      curl_easy_strerror(code), status);
	}
	/* The answer goes with the request: copy what is read after it. */
	gb = fyai_ctx_transient_gb(fyai_mcp_state_ctx(mc));
	result = gb ? fy_gb_internalize(gb, result) : fy_invalid;
	edata = gb ? fy_gb_internalize(gb, edata) : fy_invalid;
	jsonrpc_request_destroy(req);
	su->req = NULL;

	if (!ok) {
		if (status == 401 && mcp->auth_mode == MCP_AUTH_OAUTH) {
			/*
			 * JSON-RPC quite correctly diagnosed the unsuccessful
			 * response. OAuth is now recovering from that 401, so
			 * release its error latch. Any discovery failure below
			 * becomes the visible cause instead of debug unwind.
			 */
			fyai_diag_reset(mc->diag);
			mcp->oauth_force_refresh = mcp->auth_token &&
				*mcp->auth_token;
			if (mcp->oauth_refresh_timer) {
				fyai_event_source_remove(
					mcp->oauth_refresh_timer);
				mcp->oauth_refresh_timer = NULL;
			}
			mcp_oauth_refresh_release(mcp);
			if (!mcp_oauth_discovery_start(su))
				return;
			mcp_startup_settle(su, MCP_SRV_FAILED);
			return;
		}
		if (su->phase == MCP_SU_PROBE &&
		    mcp_probe_failed(su, status, code, ecode, edata))
			return;
		if (!mcp_startup_terminal(mcp, status, code) &&
		    su->attempt + 1 < MCP_STARTUP_RETRIES) {
			su->attempt++;
			el = fyai_loop_get(mc->loop);
			if (el && !fyai_event_add_timer(el, 100 << su->attempt,
					0, mcp_startup_retry, su, &su->timer))
				return;
		}
		mcp_startup_settle(su, MCP_SRV_FAILED);
		return;
	}
	switch (su->phase) {
	case MCP_SU_PROBE:
		mcp_probe_answer(su, result);
		break;
	case MCP_SU_INIT:
		protocol = fy_get(result, "protocolVersion", "");
		if (!fy_str_empty(protocol) && !mcp_legacy_version_supported(protocol)) {
			fyai_error(fyai_mcp_state_ctx(mc),
				   "MCP server '%s' answered with the "
				   "unsupported protocol version '%s'",
				   mcp->name, protocol);
			mcp_startup_settle(su, MCP_SRV_FAILED);
			return;
		}
		mcp->resources_supported = fy_is_mapping(fy_get(
			fy_get(result, "capabilities", fy_map_empty),
			"resources", fy_invalid));
		mcp_events_negotiated(mcp);
		mcp_channel_negotiated(mcp, result);
		mcp_keep_instructions(mcp, result);
		caps = fy_get(result, "capabilities", fy_map_empty);
		tools = fy_get(caps, "tools", fy_map_empty);
		mcp->tools_list_changed = fy_get(tools, "listChanged", false);
		if (!fy_str_empty(protocol))
			mcp->protocol_version =
				fy_gb_intern_string(mc->cfg->gb, protocol);
		mcp_startup_enter(su, MCP_SU_NOTIFY);
		break;
	case MCP_SU_NOTIFY:
		mcp_startup_enter(su, MCP_SU_DISCOVER);
		break;
	case MCP_SU_DISCOVER:
		mcp_startup_collect(mcp, result);
		cursor = fy_get(result, "nextCursor", "");
		free(su->cursor);
		su->cursor = *cursor ? strdup(cursor) : NULL;
		if (su->cursor)
			mcp_startup_enter(su, MCP_SU_DISCOVER);
		else
			mcp_startup_after(su, false);
		break;
	case MCP_SU_EVENTS:
		mcp->ev.kinds = mcp_events_collect(mcp, mcp->ev.kinds,
						      result);
		cursor = fy_get(result, "nextCursor", "");
		free(su->cursor);
		su->cursor = *cursor ? strdup(cursor) : NULL;
		if (su->cursor) {
			mcp_startup_enter(su, MCP_SU_EVENTS);
			break;
		}
		mcp->ev.listed = true;
		mcp_actions_apply(mcp);
		mcp_events_subscribe(mcp);
		mcp_startup_after(su, true);
		break;
	case MCP_SU_SKILLS:
		mcp->skills = fy_gb_internalize(mc->cfg->gb,
			fyai_mcp_skills_collect(fyai_mcp_state_ctx(mc),
				mc->cfg->gb, mcp->name, mcp->skills,
				fy_get(result, "skills", fy_invalid)));
		cursor = fy_get(result, "nextCursor", "");
		free(su->cursor);
		su->cursor = *cursor ? strdup(cursor) : NULL;
		if (su->cursor)
			mcp_startup_enter(su, MCP_SU_SKILLS);
		else
			mcp_startup_settle(su, MCP_SRV_READY);
		break;
	}
}

/*
 * The only place that builds the params of a request to a server. In the
 * modern era every request carries its version and what the client offers in
 * _meta; the legacy era sends the params as they are.
 */
fy_generic mcp_request_params_progress(struct fyai_mcp_ctx *mcp,
					      struct fy_generic_builder *gb,
					      fy_generic params,
					      long long progress)
{
	fy_generic info, meta, caps, ext;

	if (progress >= 0 && fy_is_mapping(params)) {
		meta = fy_get(params, "_meta", fy_map_empty);
		meta = fy_assoc(gb, meta, "progressToken", progress);
		params = fy_assoc(gb, params, "_meta", meta);
	}
	if (mcp->era == MCP_ERA_LEGACY)
		return params;
	if (!fy_is_mapping(params))
		params = fy_map_empty;
	info = fy_mapping(gb, "name", "fyai", "version", VERSION);
	caps = mcp_base_capabilities(mcp, gb);
	if (mcp->tasks_enabled || mcp->events_wanted) {
		ext = fy_map_empty;
		if (mcp->tasks_enabled)
			ext = fy_assoc(gb, ext,
				MCP_EXT_TASKS, fy_map_empty);
		if (mcp->events_wanted)
			ext = fy_assoc(gb, ext,
				MCP_EXT_EVENTS, fy_map_empty);
		if (mcp->events_wanted && mcp->outcomes_wanted)
			ext = fy_assoc(gb, ext, MCP_EXT_DELIVERY, fy_map_empty);
		caps = fy_assoc(gb, caps, "extensions", ext);
	}
	meta = fy_get(params, "_meta", fy_map_empty);
	meta = fy_assoc(gb, meta, MCP_META_VERSION, mcp->protocol_version);
	meta = fy_assoc(gb, meta, MCP_META_CAPS, caps);
	meta = fy_assoc(gb, meta, MCP_META_CLIENT, info);
	return fy_assoc(gb, params, "_meta", meta);
}

fy_generic mcp_request_params(struct fyai_mcp_ctx *mcp,
				     struct fy_generic_builder *gb,
				     fy_generic params)
{
	return mcp_request_params_progress(mcp, gb, params, -1);
}

/* (Re)submit the request for the current phase. The id is fixed on phase entry
 * and reused here so a retry replays with the same id, as the protocol
 * wants.
 */
static void mcp_startup_step(struct mcp_startup *su)
{
	struct fyai_mcp_ctx *mcp = su->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb;
	struct fyai_event_loop *el;
	const char *method;
	fy_generic params;
	bool notification = false;

	gb = fyai_transient_get(mc->transient);
	if (!gb) {
		fyai_diag_type(mc->diag, FYAIET_ERROR, "%s could not acquire transient storage",
			   mcp->name);
		mcp_startup_settle(su, MCP_SRV_FAILED);
		return;
	}

	switch (su->phase) {
	case MCP_SU_PROBE:
		method = "server/discover";
		params = fy_map_empty;
		break;
	case MCP_SU_INIT:
		method = "initialize";
		params = fy_mapping(gb,
			"protocolVersion", mcp->protocol_version,
			"capabilities", mcp_client_capabilities(mcp, gb),
			"clientInfo", fy_mapping("name", "fyai",
						 "version", VERSION));
		break;
	case MCP_SU_NOTIFY:
		method = "notifications/initialized";
		notification = true;
		params = fy_map_empty;
		break;
	case MCP_SU_DISCOVER:
		method = "tools/list";
		params = su->cursor ? fy_mapping(gb,
				"cursor", su->cursor) : fy_map_empty;
		break;
	case MCP_SU_EVENTS:
		method = "events/list";
		params = su->cursor ? fy_mapping(gb,
				"cursor", su->cursor) : fy_map_empty;
		break;
	case MCP_SU_SKILLS:
		method = "skills/list";
		params = su->cursor ? fy_mapping(gb,
				"cursor", su->cursor) : fy_map_empty;
		break;
	default:
		mcp_startup_settle(su, MCP_SRV_FAILED);
		return;
	}
	if (su->phase != MCP_SU_INIT && su->phase != MCP_SU_NOTIFY)
		params = mcp_request_params(mcp, gb, params);
	su->req = jsonrpc_request_submit(mcp->conn, method, params, su->id,
			notification, mcp_startup_req_done, su);
	if (!su->req) {
		mcp_startup_settle(su, MCP_SRV_FAILED);
		return;
	}
	/* A failed probe is an answer, not an error: the era falls back. */
	if (su->phase == MCP_SU_PROBE) {
		jsonrpc_request_quiet(su->req);
		su->probe_timed_out = false;
		el = fyai_loop_get(mc->loop);
		if (el)
			if (fyai_event_add_timer(el, mc->cfg->mcp_probe_timeout * 1000, 0, mcp_probe_timeout, su, &su->timer))
				fyai_diag_type(mc->diag, FYAIET_WARNING,
					       "MCP: could not limit the protocol probe");
	}
}

/* Advance to @phase with a fresh retry budget and, for a request phase, a fresh
 * id (a notification keeps id 0), then submit it. */
void mcp_startup_enter(struct mcp_startup *su,
			      enum mcp_startup_phase phase)
{
	su->phase = phase;
	su->attempt = 0;
	su->id = phase == MCP_SU_NOTIFY ? 0 :
		jsonrpc_conn_next_id(su->mcp->conn);
	mcp_startup_step(su);
}

/* Begin a created server's asynchronous startup. */
void mcp_startup_begin(struct fyai_mcp_ctx *mcp)
{
	struct mcp_startup *su;

	su = calloc(1, sizeof(*su));
	if (!su) {
		mcp->state = MCP_SRV_FAILED;
		return;
	}
	su->mcp = mcp;
	mcp->startup = su;
	mcp_startup_enter(su, mcp_startup_first(su->mcp));
}

int mcp_stdio_spawn(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
			   fy_generic config)
{
	int inpipe[2] = { -1, -1 }, outpipe[2] = { -1, -1 };
	fy_generic args, env;
	fy_generic item, key;
	const char *command, *cwd, *name, *value;
	char **argv;
	pid_t pid;
	size_t i, argc;
	int rc;

	args = fy_get(config, "args", fy_seq_empty);
	env = fy_get(config, "env", fy_invalid);
	/* Copies: a short string does not outlive the generic it lives in. */
	command = fy_gb_intern_string(mc->cfg->gb, fy_get(config, "command", ""));
	cwd = fy_gb_intern_string(mc->cfg->gb, fy_get(config, "cwd", ""));
	fyai_diag_check(mc->diag, command && cwd, err_out,
			 "MCP stdio server '%s' could not keep its command",
			 mcp->name);
	fyai_diag_check(mc->diag, fy_is_sequence(args), err_out,
			 "MCP stdio server '%s' args must be a sequence", mcp->name);
	fyai_diag_check(mc->diag, fy_is_invalid(env) ||
			 fy_is_mapping(env), err_out,
			 "MCP stdio server '%s' env must be a mapping", mcp->name);

	argc = fy_len(args);
	fyai_diag_check(mc->diag, *command, err_out,
			 "MCP stdio server '%s' has no command", mcp->name);

	argv = alloca((argc + 2) * sizeof(*argv));

	i = 0;
	argv[i++] = (char *)command;
	/*
	 * A short string lives in the generic itself, which the next step of
	 * the loop overwrites: keep a copy of each argument.
	 */
	fy_foreach(item, args)
		argv[i++] = (char *)fy_gb_intern_string(mc->cfg->gb,
							fy_castp(&item, ""));
	argv[i] = NULL;

	rc = pipe(inpipe);
	if (!rc)
		rc = pipe(outpipe);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP stdio server '%s' could not create pipes: %s",
			 mcp->name, strerror(errno));
	rc = fcntl(inpipe[0], F_SETFD, FD_CLOEXEC);
	if (!rc)
		rc = fcntl(inpipe[1], F_SETFD, FD_CLOEXEC);
	if (!rc)
		rc = fcntl(outpipe[0], F_SETFD, FD_CLOEXEC);
	if (!rc)
		rc = fcntl(outpipe[1], F_SETFD, FD_CLOEXEC);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "MCP stdio server '%s' could not protect pipes: %s",
			 mcp->name, strerror(errno));

	pid = fork();
	fyai_diag_check(mc->diag, pid >= 0, err_out,
			 "MCP stdio server '%s' could not fork: %s",
			 mcp->name, strerror(errno));

	if (!pid) {
		struct fyai_child_spec spec = {};

		signal(SIGPIPE, SIG_DFL);
		close(inpipe[1]);
		close(outpipe[0]);
		inpipe[1] = outpipe[0] = -1;

		/* Run the configured server on pipes without model confinement. */
		spec.in_fd = inpipe[0];
		spec.out_fd = outpipe[1];
		spec.err_fd = -1;
		spec.ctty_fd = -1;
		spec.own_session = true;
		spec.workdir = cwd;
		rc = fyai_child_exec_prepare(fyai_mcp_state_ctx(mc), &spec);
		if (rc)
			_exit(rc);
		/* A command that the model gave runs as its shell commands do. */
		if (mcp->by_model && fyai_tools_confine(fyai_mcp_state_ctx(mc)))
			_exit(126);

		/* Apply configured variables after removing credentials. */
		if (fy_is_mapping(env)) {
			fy_foreach(key, env) {
				name = fy_castp(&key, "");
				value = fy_get(env, key, "");

				if (setenv(name, value, 1))
					_exit(126);
			}
		}
		execvp(command, argv);
		_exit(127);
	}
	close(inpipe[0]);
	close(outpipe[1]);
	inpipe[0] = outpipe[1] = -1;

	mcp->pid = pid;
	mcp->stdin_fd = inpipe[1];
	mcp->stdout_fd = outpipe[0];
	return 0;

err_out:
	for (i = 0; i < ARRAY_SIZE(inpipe); i++) {
		if (inpipe[i] >= 0)
			close(inpipe[i]);
	}
	for (i = 0; i < ARRAY_SIZE(outpipe); i++) {
		if (outpipe[i] >= 0)
			close(outpipe[i]);
	}
	return -1;
}

/* The connection to the process of a stdio server. */
struct jsonrpc_conn *mcp_stdio_conn(struct fyai_mcp *mc,
					   struct fyai_mcp_ctx *mcp)
{
	struct jsonrpc_conn *conn;

	conn = jsonrpc_conn_stdio(fyai_jsonrpc_cfg(fyai_mcp_state_ctx(mc)), mcp->stdin_fd,
				  mcp->stdout_fd, mcp->timeout, mcp->name, "mcp");
	if (!conn)
		return NULL;
	jsonrpc_conn_cancel_notify(conn, true);
	/* Events, their kinds and ping arrive unasked. */
	(void)jsonrpc_conn_serve(conn, mcp_serve, mcp);
	if (fy_is_mapping(mcp->spawn_config))
		jsonrpc_conn_on_close(conn, mcp_source_closed, mcp);
	return conn;
}

/* Start the source again after its wait. */
static void mcp_source_restart_schedule(struct fyai_mcp_ctx *mcp)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);
	long long now = (long long)fyai_event_now_ms();

	if (mcp->restart_timer || !el)
		return;
	if (mcp->up_since && now - mcp->up_since >= MCP_RESTART_STABLE_MS)
		mcp->restart_ms = 0;
	mcp->up_since = 0;
	mcp->restart_ms = mcp->restart_ms ? mcp->restart_ms * 2 :
			  MCP_RESTART_FIRST_MS;
	if (mcp->restart_ms > MCP_RESTART_MAX_MS)
		mcp->restart_ms = MCP_RESTART_MAX_MS;
	if (fyai_event_add_timer(el, mcp->restart_ms, 0, mcp_source_restart,
				 mcp, &mcp->restart_timer)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "source '%s' went down and cannot be started "
			       "again", mcp->name);
		return;
	}
	fyai_diag_type(mc->diag, FYAIET_WARNING,
		       "source '%s' went down; it starts again in %lld ms",
		       mcp->name, mcp->restart_ms);
}

/*
 * The connection of a configured source closed: its process ended, or broke
 * the protocol. This runs within the connection, which goes in the restart.
 */
static void mcp_source_closed(void *data)
{
	struct fyai_mcp_ctx *mcp = data;
	struct fyai_mcp *mc = mcp_owner(mcp);

	if (mc->stopping || mcp->removed)
		return;
	mcp_source_restart_schedule(mcp);
	mcp_sources_publish(mc);
}

static enum fyai_event_action mcp_source_restart(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp = ev->userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);
	int status;

	mcp->restart_timer = NULL;
	if (mc->stopping || mcp->removed)
		return FYAIEA_CONTINUE;
	/* What is left of the last start. */
	if (mcp->startup) {
		if (mcp->startup->timer)
			fyai_event_source_remove(mcp->startup->timer);
		jsonrpc_request_destroy(mcp->startup->req);
		free(mcp->startup->cursor);
		free(mcp->startup);
		mcp->startup = NULL;
	}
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
	/* An event that waits for its decision is sent again after the
	 * cursor; the ids that were seen drop what was taken already. */
	mcp_decisions_release(mcp);
	mcp_elicit_release(mcp);
	jsonrpc_conn_destroy(mcp->conn);
	mcp->conn = NULL;
	if (mcp->stdin_fd >= 0)
		close(mcp->stdin_fd);
	if (mcp->stdout_fd >= 0)
		close(mcp->stdout_fd);
	mcp->stdin_fd = mcp->stdout_fd = -1;
	/* The process ended, or it closed its output and is told to end. */
	if (mcp->pid > 0 && el &&
	    fyai_event_child_terminate_group(el, mcp->pid, 1000, 500, NULL)) {
		fyai_kill_group(mcp->pid, SIGKILL);
		while (waitpid(mcp->pid, &status, 0) < 0 && errno == EINTR)
			;
	}
	mcp->pid = -1;

	mcp->restarts++;
	mcp->state = MCP_SRV_CONNECTING;
	mcp->events_supported = false;
	mcp->ev.listed = false;
	/* The tools come again with the startup; until then a call fails. */
	mcp->tools = fy_seq_empty;
	mcp->tools_raw = fy_invalid;
	if (mcp_stdio_spawn(mc, mcp, mcp->spawn_config) ||
	    !(mcp->conn = mcp_stdio_conn(mc, mcp))) {
		mcp->state = MCP_SRV_FAILED;
		mcp_source_restart_schedule(mcp);
		mcp_sources_publish(mc);
		return FYAIEA_CONTINUE;
	}
	mcp_sources_publish(mc);
	mcp_startup_begin(mcp);
	return FYAIEA_CONTINUE;
}
