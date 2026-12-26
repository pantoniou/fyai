/*
 * fyai_mcp.c - minimal MCP Streamable HTTP client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fyai_host.h"
#include "fyai_sink.h"
#include "fyai_config.h"
#include "fyai_curl.h"
#include "fyai_auth_util.h"
#include "fyai_media.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_evcore.h"
#include "fyai_inbox.h"
#include "fyai_jsonrpc.h"
#include "fyai_log.h"
#include "fyai_app.h"
#include "fyai_mcp_oauth.h"
#include "fyai_oauth.h"
#include "fyai_render.h"
#include "fyai_sandbox.h"
#include "fyai_schema.h"
#include "fyai_decider.h"
#include "fyai_selfjob.h"
#include "fyai_branch.h"
#include "fyai_secret.h"
#include "fyai_skill.h"
#include "fyai_tools.h"
#include "fyai_tool_registry.h"
#include "fyai_uimodel.h"
#include "fyai_waitq.h"
#include "utils.h"
#include "fyai_shell_capture.h"

#include "fyai_mcp_proto.h"
#include "fyai_mcp_oauth_urls.h"
#include "fyai_mcp_channel.h"
#include "fyai_mcp_elicit.h"
#include "fyai_mcp_grant.h"
#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_mcp_skills.h"
#include "fyai_ask.h"
#include "fyai_ui.h"
#include "fyai_agent.h"
#include "fyai_oauth.h"

#define MCP_PREFIX "mcp__"
#define MCP_DIRECT_TOOL_LIMIT 8
#define MCP_SEARCH_RESULT_LIMIT 8
/*
 * A configured source over stdio whose process ends starts again: first
 * after this wait, which doubles each time up to the most. A source that
 * stayed up this long starts again at the first wait.
 */
#define MCP_RESTART_FIRST_MS	500
#define MCP_RESTART_MAX_MS	30000
#define MCP_RESTART_STABLE_MS	30000
/* How long a decision of a route may take, by default, in seconds. */
#define MCP_DECIDE_TIMEOUT	120
/* The longest that a deferred event waits, in seconds. */
#define MCP_DEFER_MAX		(24 * 3600)
/*
 * Defaults for attached event sources: state retention grace period (seconds)
 * after disconnect, and the heartbeat of its events (seconds). A source that
 * is silent for three heartbeats is detached.
 */
#define MCP_ATTACH_GRACE	300
#define MCP_ATTACH_HEARTBEAT	30

enum mcp_transport {
	MCP_TRANSPORT_HTTP,
	MCP_TRANSPORT_STDIO,
	MCP_TRANSPORT_TUNNEL,
};

static const char *mcp_transport_name(enum mcp_transport transport)
{
	return transport == MCP_TRANSPORT_STDIO ? "stdio" :
	       transport == MCP_TRANSPORT_TUNNEL ? "tunnel" : "http";
}

enum mcp_auth_mode {
	MCP_AUTH_BEARER,
	MCP_AUTH_OAUTH,
};

enum mcp_token_auth_method {
	MCP_TOKEN_AUTH_NONE,
	MCP_TOKEN_AUTH_POST,
	MCP_TOKEN_AUTH_BASIC,
	MCP_TOKEN_AUTH_AUTO,	/* configured client: the metadata decides */
	MCP_TOKEN_AUTH_KEY,	/* private_key_jwt */
};

/* How a token is obtained. Only the first one uses a browser. */
enum mcp_oauth_grant {
	MCP_GRANT_CODE,			/* authorization_code with PKCE */
	MCP_GRANT_CLIENT_CREDENTIALS,
	MCP_GRANT_JWT_BEARER,		/* the identity of a workload */
	MCP_GRANT_ENTERPRISE,		/* token exchange, then JWT bearer */
};

/*
 * Whether tokens are bound to a key of the client (RFC 9449). DISABLED is
 * final; ALLOWED becomes ACTIVE when the authorization server offers it.
 */
enum mcp_dpop_state {
	MCP_DPOP_DISABLED,	/* by the configuration */
	MCP_DPOP_ALLOWED,	/* when the authorization server offers it */
	MCP_DPOP_ACTIVE,	/* offered: token requests carry a proof */
};

enum mcp_token_type {
	MCP_TOKEN_BEARER,
	MCP_TOKEN_DPOP,
};

enum mcp_server_state {
	MCP_SRV_CONNECTING,	/* startup handshake in flight */
	MCP_SRV_READY,		/* initialized and tools discovered */
	MCP_SRV_FAILED,		/* terminal failure; dropped from the catalogue */
};

struct mcp_startup;
struct mcp_oauth_discovery;
struct mcp_decision;

struct mcp_elicit;
struct mcp_ev_stream;

/*
 * The window of in-flight events at fyai (see mcp_ev_window_full()):
 *   OPEN   -- the window is full    -->  PAUSED
 *   PAUSED -- half of it is free    -->  OPEN
 */
enum mcp_ev_window {
	MCP_EVWIN_OPEN,
	MCP_EVWIN_PAUSED,
};

struct fyai_mcp_ctx {
	struct fyai_mcp_ctx *next;
	struct fyai_mcp *owner;
	struct jsonrpc_conn *conn;
	struct mcp_startup *startup;
	struct mcp_oauth_discovery *oauth_discovery;
	/* The token refresh: its request, and the startup that waits for it. */
	struct fyai_mcp_oauth_refresh *oauth_refresh;
	struct mcp_startup *oauth_refresh_su;
	struct fyai_event_source *oauth_refresh_timer;
	fy_generic tools;
	bool resources_supported;
	/* The skills extension: declared, and what skills/list gave. */
	bool skills_supported;
	bool skills_dir_read;
	fy_generic skills;		/* checked entries, in the config builder */
	fy_generic skills_config;	/* `skills` of the server entry */
	/*
	 * The event source. The configuration asks for events, the server
	 * declared them, and fyai listed the kinds (name -> kind, in the arena
	 * builder). The cursor is the last that fyai acknowledged; the credits
	 * are what the server may still send. A relist after list_changed
	 * collects the kinds of its pages until the last one.
	 */
	bool events_wanted;
	bool events_supported;
	/* A Claude Code channel server, which is a source of one kind. */
	struct mcp_channel *channel;		/* NULL: none */
	struct fyai_event_source *channel_drain; /* empties its backlog */
	fy_generic channel_config;	/* `channel` of the server entry */
	/*
	 * A source that the model started with source_start: its command runs
	 * under the tool sandbox, it holds the scope of the exchange while it
	 * lives, and cancel stops it. A stopped one stays in the list, out of
	 * every lookup, until the session ends: a request in flight on its
	 * connection may still finish.
	 */
	bool by_model;
	bool removed;
	/*
	 * True for an attached source whose generator connects in and exchanges
	 * frames over a tunnel (see fyai_mcp_attach()).
	 */
	bool attached;
	/*
	 * True for an attached source whose generator disconnected while its
	 * grace period is still active. Removed from active lookups, but
	 * retains cursor, seen IDs, and counters so a reconnecting generator
	 * resumes state and late acknowledgements still apply. @grace_s and
	 * @heartbeat_s come from the source config entry (in seconds).
	 */
	bool detached;
	void (*lost)(void *userdata);
	void *lost_data;
	long long grace_s;
	long long heartbeat_s;		/* the heartbeat of events/stream */
	struct fyai_event_source *grace_timer;
	struct fyai_scope_pin pin;
	/*
	 * A configured source over stdio is started again when its process
	 * ends: its configuration, the wait before the next start, the timer
	 * of that start, when it was last up, and how many starts it took.
	 */
	fy_generic spawn_config;
	struct fyai_event_source *restart_timer;
	long long restart_ms;
	long long up_since;
	unsigned int restarts;
	/* Event core state: kinds, credits, trust, and routing. */
	struct fyai_evcore ev;
	struct jsonrpc_request *event_relist;
	bool events_dirty;		/* changed again during the relist */
	/* The tool list again, after notifications/tools/list_changed. */
	struct jsonrpc_request *tools_relist;
	fy_generic tools_new, tools_raw_new;	/* gathered until whole */
	bool tools_dirty;		/* changed again during the relist */
	bool tools_list_changed;	/* the server declared tools.listChanged */
	struct jsonrpc_request *listen_req;	/* modern subscriptions/listen */
	/* The restart of a listen that the server ended. */
	struct fyai_event_source *listen_timer;
	unsigned int listen_fails;	/* ends with no message in between */
	bool listen_lost;		/* changes can be unseen: list again */
	struct fyai_mcp_call_request *task_calls;	/* calls that wait on a task */
	fy_generic event_relist_kinds;
	fy_generic event_policy;	/* per kind settings of the user */
	/*
	 * Raw tool definitions returned by the server, prior to binding event
	 * kind actions.
	 */
	fy_generic tools_raw;
	/* The events that wait for a decision of their route, or its time. */
	struct mcp_decision *decisions;
	enum mcp_server_state state;
	enum mcp_transport transport;
	enum mcp_auth_mode auth_mode;
	CURL *curl;
	pid_t pid;
	int stdin_fd;
	int stdout_fd;
	const char *session_id;
	const char *name;
	const char *endpoint;
	const char *auth_token;
	const char *protocol_version;
	/* The era: fixed by the configuration or found by the probe. */
	enum mcp_proto_mode proto_mode;
	enum mcp_era era;
	const char *legacy_version;	/* what initialize asks for */
	bool reprobed;			/* the probe already took a version from -32022 */
	const char *instructions;	/* the server text for the model, or NULL */
	fy_generic roots;		/* the roots of the configuration, or invalid */
	struct mcp_elicit *elicits;	/* forms that wait for the user */
	bool tasks_enabled;		/* declare the tasks extension */
	bool tasks_offered;		/* the modern server declared it too */
	bool outcomes_wanted;		/* event_outcomes: offer the delivery extension */
	bool delivery;			/* the server takes the delivery extension's outcomes */
	struct mcp_ev_stream *ev_streams;
	enum mcp_ev_window ev_window;
	char *oauth_resource_metadata;
	const char *oauth_resource;
	const char *oauth_issuer;
	bool oauth_iss_required;	/* the metadata says responses carry iss */
	char *oauth_stepup;		/* scopes that a 403 asked for */
	char *oauth_scope_hint;		/* scope of the challenge or scopes_supported */
	const char *oauth_authorization_endpoint;
	const char *oauth_token_endpoint;
	const char *oauth_registration_endpoint;
	const char *oauth_client_id;
	char *oauth_client_secret;
	char *oauth_access_token;
	char *oauth_refresh_token;
	/* The copy of the access token that auth_token names; see bearer_set. */
	char *oauth_bearer;
	const char *oauth_scopes;
	const char *oauth_client_metadata_url;	/* CIMD client id, or NULL */
	enum mcp_oauth_grant oauth_grant;
	EVP_PKEY *oauth_client_key;		/* of private_key_jwt */
	fy_generic oauth_assertion_ref;		/* of the JWT bearer grant */
	/* The identity provider of an enterprise, for the token exchange. */
	const char *oauth_idp_endpoint;
	const char *oauth_idp_client_id;
	fy_generic oauth_idp_secret_ref;
	fy_generic oauth_idp_token_ref;
	enum mcp_dpop_state dpop;
	enum mcp_token_type oauth_token_type;
	EVP_PKEY *dpop_key;
	char *dpop_as_nonce;			/* of the authorization server */
	char *dpop_rs_nonce;			/* of the MCP server */
	const char *oauth_redirect_uri;
	const char *oauth_redirect_host;
	const char *oauth_redirect_path;
	const char *oauth_access_type;
	const char *oauth_prompt;
	const char *last_error;
	time_t oauth_expires_at;
	enum mcp_token_auth_method oauth_token_auth_method;
	unsigned short oauth_redirect_port;
	bool oauth_client_configured;
	bool oauth_allow_browser;
	bool oauth_force_refresh;
	bool oauth_force_login;
	int timeout;
	bool recovering;

	/* Asynchronous teardown state, driven by fyai_mcp_cleanup(). */
	struct fyai_curl_transfer *del_xfer;
	struct curl_slist *del_headers;
	struct fyai_buf del_resp;
	struct fyai_event_source *term_src;
	bool del_done;
	bool term_done;
};

/* Keep @s for the life of the process, in the builder of the configuration. */
static const char *mcp_keep(struct fyai_mcp *mc, const char *s)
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

/* The component that a connection stands on; many connections stand on one. */
static inline struct fyai_mcp *mcp_owner(const struct fyai_mcp_ctx *mcp)
{
	return mcp->owner;
}

static const char *mcp_http_user_agent(void *userdata)
{
	return mcp_owner(userdata)->link->user_agent;
}

static void mcp_oauth_secret_free(char **secretp)
{
	size_t len;

	if (!secretp || !*secretp)
		return;
	len = strlen(*secretp);
	fyai_secret_clear_and_free(secretp, &len);
}

/* The keys and nonces of a server. */
static void mcp_oauth_keys_free(struct fyai_mcp_ctx *mcp)
{
	EVP_PKEY_free(mcp->oauth_client_key);
	mcp->oauth_client_key = NULL;
	EVP_PKEY_free(mcp->dpop_key);
	mcp->dpop_key = NULL;
	free(mcp->dpop_as_nonce);
	free(mcp->dpop_rs_nonce);
	mcp->dpop_as_nonce = mcp->dpop_rs_nonce = NULL;
}

struct fyai_mcp_oauth_refresh;

/*
 * The server goes away while a refresh runs: the refresh is stopped, and a
 * token request that is out finishes by itself and saves its answer.
 */
static void mcp_oauth_refresh_release(struct fyai_mcp_ctx *mcp)
{
	if (!mcp->oauth_refresh)
		return;
	fyai_mcp_oauth_refresh_cancel(mcp->oauth_refresh);
	/* The callback of a cancel does not clear what the owner holds. */
	if (mcp->oauth_refresh) {
		fyai_mcp_oauth_refresh_destroy(mcp->oauth_refresh);
		mcp->oauth_refresh = NULL;
		mcp->oauth_refresh_su = NULL;
	}
}

static void mcp_set_error(struct fyai_mcp_ctx *mcp, const char *fmt, ...)
{
	va_list ap;
	char *message;

	va_start(ap, fmt);
	message = fy_vsprintfa(fmt, ap);
	va_end(ap);
	mcp->last_error = fy_gb_intern_string(mcp_owner(mcp)->cfg->gb, message);
}

static void mcp_stdio_stop(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp);

/*
 * Extract one auth-param from a WWW-Authenticate challenge. MCP metadata URLs
 * are quoted strings in practice, but accepting a token value makes the parser
 * tolerant of otherwise valid producers. Backslash quoting is decoded in the
 * returned allocation.
 */
static char *mcp_auth_param(const char *challenge, const char *name)
{
	const char *p;
	const char *start;
	char *out;
	char *dst;
	size_t name_len;

	if (!challenge || !name)
		return NULL;
	name_len = strlen(name);
	for (p = challenge; *p;) {
		while (*p && (isspace((unsigned char)*p) || *p == ','))
			p++;
		if (strlen(p) <= name_len ||
		    strncasecmp(p, name, name_len) ||
		    p[name_len] != '=') {
			while (*p && *p != ',' &&
			       !isspace((unsigned char)*p))
				p++;
			continue;
		}
		p += name_len + 1;
		if (*p != '"') {
			start = p;
			while (*p && *p != ',' &&
			       !isspace((unsigned char)*p))
				p++;
			return strndup(start, (size_t)(p - start));
		}
		p++;
		start = p;
		while (*p && *p != '"') {
			if (*p == '\\' && p[1])
				p++;
			p++;
		}
		out = malloc((size_t)(p - start) + 1);
		if (!out)
			return NULL;
		dst = out;
		for (p = start; *p && *p != '"'; p++) {
			if (*p == '\\' && p[1])
				p++;
			*dst++ = *p;
		}
		*dst = '\0';
		return out;
	}
	return NULL;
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
static int mcp_auth_headers(struct fyai_mcp_ctx *mcp, const char *http_method,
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
static bool mcp_http_retry(void *userdata, long status, const char *challenge,
			   const char *http_method, struct curl_slist **headers)
{
	struct fyai_mcp_ctx *mcp = userdata;

	return status == 401 && challenge &&
	       mcp->oauth_token_type == MCP_TOKEN_DPOP &&
	       strstr(challenge, "use_dpop_nonce") &&
	       !mcp_auth_headers(mcp, http_method, headers);
}

static int mcp_http_add_headers(void *userdata,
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


static void mcp_http_response_header(void *userdata, const char *line,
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

bool fyai_mcp_tool_name(const char *name)
{
	return name && !strncmp(name, MCP_PREFIX, sizeof(MCP_PREFIX) - 1) &&
		strstr(name + sizeof(MCP_PREFIX) - 1, "__");
}

fy_generic fyai_mcp_tools(struct fyai_mcp *mc)
{
	return fy_is_valid(mc->tools) ? mc->tools : fy_seq_empty;
}

bool fyai_mcp_enabled(const struct fyai_mcp *mc)
{
	return mc->cfg->mcp_enabled || mc->invocation;
}

bool fyai_mcp_deferred(struct fyai_mcp *mc)
{
	return fyai_mcp_enabled(mc) &&
		fy_len(fyai_mcp_tools(mc)) > MCP_DIRECT_TOOL_LIMIT;
}

bool fyai_mcp_tool_active(struct fyai_mcp *mc, const char *name)
{
	fy_generic item;

	if (!fy_is_valid(mc->active_tools))
		return false;
	fy_foreach(item, mc->active_tools)
		if (fy_equal(item, name))
			return true;
	return false;
}

static bool mcp_contains_case(const char *haystack, const char *needle)
{
	size_t len = strlen(needle);

	for (; *haystack; haystack++)
		if (!strncasecmp(haystack, needle, len))
			return true;
	return false;
}

/* A search activates only the returned schemas for later model requests. */
static fy_generic fyai_mcp_tool_search(struct fyai_ctx *ctx, fy_generic args,
				       bool *okp)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic query_v = fy_get(args, "query", fy_invalid);
	fy_generic tools = fyai_mcp_tools(ctx->mcp), tool, fn, out = fy_seq_empty;
	const char *query = fy_castp(&query_v, "");
	const char *name, *description;
	size_t count = 0;
	bool more = false;

	*okp = false;
	if (!*query)
		return fy_value(gb, "tool error: query is empty");
	if (strlen(query) > 128)
		return fy_value(gb, "tool error: query exceeds 128 bytes");
	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		name = fy_get(fn, "name", "");
		description = fy_get(fn, "description", "");
		if (!fyai_skill_tool_allowed(ctx, name))
			continue;
		if (!mcp_contains_case(name, query) &&
		    !mcp_contains_case(description, query))
			continue;
		if (count == MCP_SEARCH_RESULT_LIMIT) {
			more = true;
			break;
		}
		out = fy_append(gb, out, fy_mapping(gb,
			"name", name, "description",
			fy_stringf(gb, "%.256s", description)));
		if (!fyai_mcp_tool_active(ctx->mcp, name)) {
			if (!fy_is_valid(ctx->mcp->active_tools))
				ctx->mcp->active_tools = fy_seq_empty;
			ctx->mcp->active_tools = fy_append(ctx->arena->gb,
				ctx->mcp->active_tools, fy_value(ctx->arena->gb, name));
		}
		count++;
	}
	if (count && fyai_request_state_apply(ctx))
		return fy_value(gb, "tool error: could not activate MCP tools");
	*okp = true;
	return fy_mapping(gb, "tools", out,
		"more", more,
		"total", (long long)fy_len(tools));
}

static fy_generic mcp_resource_tool(struct fyai_ctx *ctx, fy_generic args,
				    bool *okp);

static fy_generic mcp_search_describe(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb,
				     fy_generic tool)
{
	(void)gb;
	return fyai_mcp_deferred(ctx->mcp) ? tool : fy_invalid;
}

static fy_generic mcp_resource_describe(struct fyai_ctx *ctx,
				       struct fy_generic_builder *gb,
				       fy_generic tool)
{
	struct fyai_mcp_ctx *mcp;

	(void)gb;
	for (mcp = ctx->mcp->conns; mcp; mcp = mcp->next)
		if (mcp->state == MCP_SRV_READY && mcp->resources_supported)
			return tool;
	return fy_invalid;
}

static void mcp_search_head(struct fyai_ctx *ctx, FILE *mf,
			    struct fy_generic_builder *gb, fy_generic args,
			    int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**tool search** %s\n\n", fy_get(args, "query", ""));
}

static void mcp_resource_head(struct fyai_ctx *ctx, FILE *mf,
			      struct fy_generic_builder *gb, fy_generic args,
			      int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**MCP resource** %s %s\n\n",
		fy_get(args, "server", ""),
		fy_get(args, "operation", ""));
}

static fy_generic mcp_source_start_tool(struct fyai_ctx *ctx, fy_generic args,
					bool *okp);

static void mcp_source_start_head(struct fyai_ctx *ctx, FILE *mf,
				  struct fy_generic_builder *gb, fy_generic args,
				  int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic name = fy_get(args, "name", fy_invalid);
	fy_generic command = fy_get(args, "command", fy_invalid);

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**source_start** %s: `%s`\n\n", fy_castp(&name, "?"),
		fy_castp(&command, ""));
}

const struct fyai_tool_def fyai_mcp_defs[] = {
	{ .name = "source_start", .run = mcp_source_start_tool,
	  .head = mcp_source_start_head,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_NOT_FOR_CHILD,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "tool_search", .run = fyai_mcp_tool_search,
	  .head = mcp_search_head, .describe = mcp_search_describe,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_WITH_MCP },
	{ .name = "mcp_resource", .run = mcp_resource_tool,
	  .head = mcp_resource_head, .describe = mcp_resource_describe,
	  .waits = fyai_mcp_skill_gates_resource,
	  .start = fyai_mcp_skill_resource_start,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_WITH_MCP },
};
const size_t fyai_mcp_defs_count = ARRAY_SIZE(fyai_mcp_defs);

static bool mcp_server_name_valid(const char *name)
{
	const unsigned char *p = (const unsigned char *)name;

	if (!p || !*p)
		return false;
	for (; *p; p++)
		if (!isalnum(*p) && *p != '_' && *p != '-')
			return false;
	return true;
}

static const char *mcp_server_auth_token(struct fyai_mcp *mc,
					 fy_generic config)
{
	fy_generic ref = fy_get(config, "auth_token", fy_invalid);
	const char *type, *value, *token;

	if (fy_is_invalid(ref))
		return mc->cfg->mcp_auth_token;
	fyai_diag_check(mc->diag, fy_is_mapping(ref), err_out,
			 "MCP auth_token must be a secret indirection mapping");
	type = fy_get(ref, "type", "");
	if (!strcmp(type, "auto"))
		return NULL;
	fyai_diag_check(mc->diag, !strcmp(type, "env"), err_out,
			 "MCP auth_token has unsupported secret type '%s'", type);
	value = fy_get(ref, "value", "");
	token = *value ? getenv(value) : NULL;
	fyai_diag_check(mc->diag, token && *token, err_out,
			 "MCP auth_token environment variable '%s' is unset", value);
	return token;
err_out:
	return NULL;
}

static int mcp_server_auth_mode(struct fyai_mcp *mc, fy_generic config,
				enum mcp_auth_mode *modep)
{
	fy_generic auth;
	const char *type;

	auth = fy_get(config, "auth", fy_invalid);
	if (fy_is_invalid(auth)) {
		*modep = MCP_AUTH_BEARER;
		return 0;
	}
	fyai_diag_check(mc->diag, fy_is_mapping(auth), err_out,
			 "MCP auth must be a mapping");
	type = fy_get(auth, "type", "");
	fyai_diag_check(mc->diag, !strcmp(type, "bearer") ||
			 !strcmp(type, "oauth"), err_out,
			 "MCP auth has unsupported type '%s'", type);
	*modep = !strcmp(type, "oauth") ? MCP_AUTH_OAUTH : MCP_AUTH_BEARER;
	return 0;

err_out:
	return -1;
}

/*
 * Set each generic of a new server context: zero memory is an empty
 * sequence, not fy_invalid.
 */
static void mcp_ctx_init_generics(struct fyai_mcp_ctx *mcp)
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

/* The most bytes of a secret that a file holds: a key or a token. */
#define MCP_SECRET_FILE_MAX	(64 * 1024)

/* The text of @path without its last newlines, allocated, or NULL. */
static char *mcp_secret_file(const char *path)
{
	char *text;
	size_t len;
	FILE *f;

	f = fopen(path, "re");
	if (!f)
		return NULL;
	text = malloc(MCP_SECRET_FILE_MAX + 1);
	len = text ? fread(text, 1, MCP_SECRET_FILE_MAX, f) : 0;
	if (!text || ferror(f) || !feof(f) || !len) {
		free(text);
		text = NULL;
	} else {
		while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
			len--;
		text[len] = '\0';
	}
	fclose(f);
	return text;
}

static char *mcp_oauth_secret(struct fyai_mcp *mc, fy_generic ref)
{
	const char *type;
	const char *name;
	const char *value;
	char *stored;
	char *secret;
	size_t secret_len;
	int rc;

	fyai_diag_check(mc->diag, fy_is_mapping(ref), err_out,
			 "MCP OAuth client secret must be an indirection");
	type = fy_get(ref, "type", "");
	name = fy_get(ref, "value", "");
	fyai_diag_check(mc->diag, *name, err_out,
			 "MCP OAuth client secret has no name");
	if (!strcmp(type, "file")) {
		secret = mcp_secret_file(name);
		fyai_diag_check(mc->diag, secret, err_out,
				 "could not read the MCP OAuth secret file "
				 "'%s'", name);
		return secret;
	}
	if (!strcmp(type, "env")) {
		value = getenv(name);
		fyai_diag_check(mc->diag, value && *value, err_out,
				 "MCP OAuth client secret environment "
				 "variable '%s' is unset", name);
		return strdup(value);
	}
	fyai_diag_check(mc->diag, !strcmp(type, "secret"), err_out,
			 "MCP OAuth client secret has unsupported type '%s'",
			 type);
	stored = strdup(fy_sprintfa("fyai:%s", name));
	fyai_diag_check(mc->diag, stored, err_out,
			 "could not build MCP OAuth secret name");
	secret = NULL;
	secret_len = 0;
	rc = fyai_secret_kernel_get(stored, &secret, &secret_len);
	free(stored);
	fyai_diag_check(mc->diag, rc == FYAI_SECRET_OK && secret && *secret,
			 err_out,
			 "MCP OAuth client secret '%s' is unavailable", name);
	return secret;

err_out:
	return NULL;
}

/* The `grant` of the auth settings and what it takes. 0, or -1. */
static int mcp_oauth_configure_grant(struct fyai_mcp *mc,
				     struct fyai_mcp_ctx *mcp, fy_generic auth)
{
	const char *grant = fy_get(auth, "grant", "authorization_code");
	fy_generic idp;

	if (!strcmp(grant, "authorization_code")) {
		mcp->oauth_grant = MCP_GRANT_CODE;
	} else if (!strcmp(grant, "client_credentials")) {
		mcp->oauth_grant = MCP_GRANT_CLIENT_CREDENTIALS;
	} else if (!strcmp(grant, "jwt_bearer")) {
		mcp->oauth_grant = MCP_GRANT_JWT_BEARER;
		mcp->oauth_assertion_ref = fy_gb_internalize(mc->cfg->gb,
				fy_get(auth, "assertion", fy_invalid));
		fyai_diag_check(mc->diag,
				 fy_is_mapping(mcp->oauth_assertion_ref), err,
				 "the jwt_bearer grant needs auth.assertion");
	} else if (!strcmp(grant, "enterprise")) {
		mcp->oauth_grant = MCP_GRANT_ENTERPRISE;
		idp = fy_get(auth, "idp", fy_map_empty);
		mcp->oauth_idp_endpoint =
			mcp_keep(mc, fy_get(idp, "token_endpoint", ""));
		mcp->oauth_idp_client_id =
			mcp_keep(mc, fy_get(idp, "client_id", ""));
		mcp->oauth_idp_secret_ref = fy_gb_internalize(mc->cfg->gb,
				fy_get(idp, "client_secret", fy_invalid));
		mcp->oauth_idp_token_ref = fy_gb_internalize(mc->cfg->gb,
				fy_get(idp, "id_token", fy_invalid));
		fyai_diag_check(mc->diag, mcp->oauth_idp_endpoint &&
				 *mcp->oauth_idp_endpoint &&
				 mcp->oauth_idp_client_id &&
				 *mcp->oauth_idp_client_id &&
				 fy_is_mapping(mcp->oauth_idp_token_ref), err,
				 "the enterprise grant needs auth.idp with "
				 "token_endpoint, client_id and id_token");
	} else {
		fyai_diag_check(mc->diag, false, err,
				 "unknown MCP OAuth grant '%s'", grant);
	}
	return 0;
err:
	return -1;
}

static int mcp_oauth_configure_client(struct fyai_mcp *mc,
				      struct fyai_mcp_ctx *mcp,
				      fy_generic auth)
{
	char *pem;
	int rc;
	fy_generic client;
	fy_generic scopes;
	fy_generic scope;
	fy_generic params;
	fy_generic emitted;
	fy_generic secret_ref;
	const char *method;
	const char *scope_text;
	CURLU *url;
	char *scheme;
	char *host;
	char *path;
	char *port;
	long port_value;
	char *endp;
	CURLUcode url_rc;

	scope_text = fy_get(auth, "client_metadata_url", "");
	if (*scope_text) {
		fyai_diag_check(mc->diag, !strncmp(scope_text, "https://", 8),
				 err_out, "MCP OAuth client_metadata_url must "
				 "be an https address");
		mcp->oauth_client_metadata_url = mcp_keep(mc, scope_text);
		fyai_diag_check(mc->diag, mcp->oauth_client_metadata_url,
				 err_out, "could not retain the client "
				 "metadata address");
	}
	mcp->dpop = fy_get(auth, "dpop", true) ? MCP_DPOP_ALLOWED :
						 MCP_DPOP_DISABLED;
	rc = mcp_oauth_configure_grant(mc, mcp, auth);
	fyai_diag_check(mc->diag, !rc, err_out, "invalid MCP OAuth grant");
	client = fy_get(auth, "client", fy_invalid);
	if (fy_is_invalid(client)) {
		fyai_diag_check(mc->diag, mcp->oauth_grant == MCP_GRANT_CODE,
				 err_out, "this MCP OAuth grant needs "
				 "auth.client");
		return 0;
	}
	fyai_diag_check(mc->diag, fy_is_mapping(client), err_out,
			 "MCP OAuth client must be a mapping");
	mcp->oauth_client_id = mcp_keep(mc, fy_get(client, "id", ""));
	mcp->oauth_redirect_uri =
		mcp_keep(mc, fy_get(client, "redirect_uri", ""));
	fyai_diag_check(mc->diag, mcp->oauth_client_id &&
			 *mcp->oauth_client_id, err_out,
			 "MCP OAuth client needs id");
	/* A grant with no browser has no redirect. */
	if (mcp->oauth_grant != MCP_GRANT_CODE)
		goto redirect_done;
	fyai_diag_check(mc->diag, mcp->oauth_redirect_uri &&
			 *mcp->oauth_redirect_uri, err_out,
			 "MCP OAuth client needs redirect_uri");
	url = curl_url();
	scheme = NULL;
	host = NULL;
	path = NULL;
	port = NULL;
	fyai_diag_check(mc->diag, url, err_out,
			 "could not parse MCP OAuth redirect");
	url_rc = curl_url_set(url, CURLUPART_URL, mcp->oauth_redirect_uri, 0);
	if (url_rc == CURLUE_OK)
		url_rc = curl_url_get(url, CURLUPART_SCHEME, &scheme, 0);
	if (url_rc == CURLUE_OK)
		url_rc = curl_url_get(url, CURLUPART_HOST, &host, 0);
	fyai_diag_check(mc->diag, url_rc == CURLUE_OK, err_url,
			 "invalid MCP OAuth redirect URI");
	fyai_diag_check(mc->diag, !strcmp(scheme, "http") &&
			 (!strcmp(host, "localhost") ||
			  !strcmp(host, "127.0.0.1")),
			 err_url,
			 "MCP OAuth redirect must use an HTTP loopback host");
	(void)curl_url_get(url, CURLUPART_PATH, &path, 0);
	(void)curl_url_get(url, CURLUPART_PORT, &port, 0);
	mcp->oauth_redirect_host = mcp_keep(mc, host);
	mcp->oauth_redirect_path =
		mcp_keep(mc, path && *path ? path : "/");
	fyai_diag_check(mc->diag, mcp->oauth_redirect_host &&
			 mcp->oauth_redirect_path, err_url,
			 "could not retain MCP OAuth redirect");
	if (port) {
		port_value = strtol(port, &endp, 10);
		fyai_diag_check(mc->diag, !*endp && port_value > 0 &&
				 port_value <= 65535, err_url,
				 "invalid MCP OAuth redirect port");
		mcp->oauth_redirect_port = (unsigned short)port_value;
	}
	curl_free(scheme);
	curl_free(host);
	curl_free(path);
	curl_free(port);
	curl_url_cleanup(url);
redirect_done:
	secret_ref = fy_get(client, "secret", fy_invalid);
	if (!fy_is_invalid(secret_ref)) {
		mcp->oauth_client_secret =
			mcp_oauth_secret(mc, secret_ref);
		fyai_diag_check(mc->diag, mcp->oauth_client_secret, err_out,
				 "could not resolve MCP OAuth client secret");
	}
	method = fy_get(client, "token_endpoint_auth_method", "");
	secret_ref = fy_get(client, "private_key", fy_invalid);
	if (fy_is_valid(secret_ref)) {
		pem = mcp_oauth_secret(mc, secret_ref);
		mcp->oauth_client_key = pem ? fyai_jose_key_load(pem) : NULL;
		mcp_oauth_secret_free(&pem);
		fyai_diag_check(mc->diag, mcp->oauth_client_key &&
				 fyai_jose_alg(mcp->oauth_client_key), err_out,
				 "the MCP OAuth private_key is not a PEM key "
				 "of P-256 or RSA");
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_KEY;
	} else if (!*method)
		mcp->oauth_token_auth_method = mcp->oauth_client_secret ?
			MCP_TOKEN_AUTH_AUTO : MCP_TOKEN_AUTH_NONE;
	else if (!strcmp(method, "none"))
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_NONE;
	else if (!strcmp(method, "client_secret_post"))
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_POST;
	else if (!strcmp(method, "client_secret_basic"))
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_BASIC;
	else
		fyai_diag_check(mc->diag, false, err_out,
				 "unsupported MCP OAuth token authentication '%s'",
				 method);
	fyai_diag_check(mc->diag, mcp->oauth_token_auth_method ==
			 MCP_TOKEN_AUTH_NONE || mcp->oauth_client_secret ||
			 mcp->oauth_client_key, err_out,
			 "MCP OAuth token authentication requires a secret");
	/* With no scopes, those that the server names are asked for. */
	scopes = fy_get(auth, "scopes", fy_invalid);
	if (fy_is_invalid(scopes))
		goto scopes_done;
	fyai_diag_check(mc->diag, fy_is_sequence(scopes) &&
			 fy_len(scopes), err_out,
			 "MCP OAuth scopes must be a list");
	emitted = fy_seq_empty;
	fy_foreach(scope, scopes) {
		scope_text = fy_castp(&scope, "");
		fyai_diag_check(mc->diag, *scope_text, err_out,
				 "MCP OAuth scope must not be empty");
		emitted = fy_append(mc->cfg->gb, emitted, scope_text);
	}
	scope_text = emit_json_string(mc->cfg->gb, emitted);
	fyai_diag_check(mc->diag, scope_text, err_out,
			 "could not retain MCP OAuth scopes");
	/*
	 * The JSON sequence is durable and unambiguous for store comparison.
	 * The authorization URL converts it back to a space-separated list.
	 */
	mcp->oauth_scopes = scope_text;
scopes_done:
	params = fy_get(auth, "authorization_params", fy_invalid);
	if (fy_is_mapping(params)) {
		mcp->oauth_access_type =
			mcp_keep(mc, fy_get(params, "access_type", ""));
		mcp->oauth_prompt =
			mcp_keep(mc, fy_get(params, "prompt", ""));
		fyai_diag_check(mc->diag, mcp->oauth_access_type &&
				 mcp->oauth_prompt, err_out,
				 "could not retain OAuth authorization params");
	}
	mcp->oauth_client_configured = true;
	return 0;

err_url:
	curl_free(scheme);
	curl_free(host);
	curl_free(path);
	curl_free(port);
	curl_url_cleanup(url);
err_out:
	return -1;
}

#define MCP_STARTUP_RETRIES 3

enum mcp_startup_phase {
	MCP_SU_PROBE,		/* server/discover, to find the era */
	MCP_SU_INIT,
	MCP_SU_NOTIFY,
	MCP_SU_DISCOVER,
	MCP_SU_EVENTS,		/* events/list, when the server has events */
	MCP_SU_SKILLS,		/* skills/list, when the server has skills */
};

/* One server's asynchronous startup handshake: initialize, initialized,
 * paginated tools/list, then paginated events/list for an event source.
 * It settles the server READY or FAILED and drives the next step from each
 * request completion. */
struct mcp_startup {
	struct fyai_mcp_ctx *mcp;
	struct jsonrpc_request *req;
	struct fyai_event_source *timer;
	char *cursor;
	long long id;			/* current request id, reused across retry */
	enum mcp_startup_phase phase;
	int attempt;
	bool probe_timed_out;		/* the probe waited the whole probe_timeout */
};

/*
 * Where a startup begins: the probe, unless the era is fixed to legacy. The
 * probe asks with the modern version in the headers; a fall back to legacy
 * puts the configured version back.
 */
static enum mcp_startup_phase mcp_startup_first(struct fyai_mcp_ctx *mcp)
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
static void mcp_sources_publish(struct fyai_mcp *mc);
static void mcp_actions_apply(struct fyai_mcp_ctx *mcp);
static void mcp_startup_step(struct mcp_startup *su);
static void mcp_startup_enter(struct mcp_startup *su,
			      enum mcp_startup_phase phase);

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

static void mcp_tools_relist(struct fyai_mcp_ctx *mcp);
static fy_generic mcp_request_params(struct fyai_mcp_ctx *mcp,
				     struct fy_generic_builder *gb,
				     fy_generic params);

/* How the request of a stream may end, and whether its failure was told. */
enum mcp_ev_end {
	MCP_EVEND_OPEN,		/* the request runs, or ended by the server */
	MCP_EVEND_CANCELLED,	/* fyai cancelled it: its end is no failure */
};

enum mcp_ev_report {
	MCP_EVREP_NONE,
	MCP_EVREP_TOLD,		/* the refusal was shown; not again */
};

/*
 * The window of in-flight events at fyai. A full window pauses the streams of
 * the server; they start again from the stored cursor when places are free,
 * so no event is lost or rejected for it.
 */
/* Places that must be free before the streams start again. */
#define MCP_EVWIN_RESUME(mcp)	(fyai_evcore_window(&(mcp)->ev) / 2)

/* One subscription to a type of event: an events/stream, or a poll loop. */
struct mcp_ev_stream {
	struct mcp_ev_stream *next;
	enum mcp_ev_end end;
	enum mcp_ev_report report;
	struct fyai_mcp_ctx *mcp;
	struct jsonrpc_request *req;
	char *name;
	bool poll;			/* events/poll on a timer, not a stream */
	bool removed;			/* its type went: freed when it ends */
	char *poll_cursor;		/* the cursor of the last poll answer */
	long long heartbeat_ms;
	unsigned int backoff_ms;
	struct fyai_event_source *silence;	/* no message for 3 heartbeats */
	struct fyai_event_source *timer;	/* the restart, or the next poll */
};

#define MCP_EV_HEARTBEAT_MS	30000LL
#define MCP_EV_BACKOFF_FIRST	500u
#define MCP_EV_BACKOFF_MAX	30000u

static enum fyai_event_action mcp_ev_stream_silent(const struct fyai_event *ev);
static void mcp_ev_stream_start(struct mcp_ev_stream *st);
static void mcp_channel_drain_later(struct fyai_mcp_ctx *mcp);
static void mcp_ev_poll_start(struct mcp_ev_stream *st);
static void mcp_events_subscribe(struct fyai_mcp_ctx *mcp);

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
static void mcp_events_subscribe(struct fyai_mcp_ctx *mcp)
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

static void mcp_ev_streams_release(struct fyai_mcp_ctx *mcp)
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

static void mcp_task_notified(struct fyai_mcp_ctx *mcp, const char *task_id);
static fy_generic mcp_task_ids(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb);

/* A message on the subscriptions/listen stream of a modern server. */
#define MCP_LISTEN_BACKOFF_MS	500
#define MCP_LISTEN_TRIES	6

static void mcp_subscribe(struct fyai_mcp_ctx *mcp);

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

static void mcp_listen_release(struct fyai_mcp_ctx *mcp)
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
static void mcp_subscribe(struct fyai_mcp_ctx *mcp)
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

static void mcp_startup_settle(struct mcp_startup *su,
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

static struct fyai_mcp_ctx *mcp_find_server(struct fyai_mcp *mc,
					    const char *name);
static struct fyai_mcp_ctx *mcp_find_detached(struct fyai_mcp *mc,
					      const char *name);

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
static fy_generic mcp_client_capabilities(struct fyai_mcp_ctx *mcp,
					  struct fy_generic_builder *gb)
{
	return mcp_base_capabilities(mcp, gb);
}

/* Read `channel` of the server entry. It makes a stdio server a source. */
static void mcp_channel_configure(struct fyai_mcp_ctx *mcp, fy_generic config)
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
static void mcp_channel_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result)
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
static void mcp_channel_message(struct fyai_mcp_ctx *mcp, fy_generic params)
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
static void mcp_events_negotiated(struct fyai_mcp_ctx *mcp)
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

static fy_generic mcp_events_collect(struct fyai_mcp_ctx *mcp,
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

static bool mcp_events_relist_submit(struct fyai_mcp_ctx *mcp,
				     const char *cursor);
static void mcp_events_relist(struct fyai_mcp_ctx *mcp);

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
static void mcp_events_relist(struct fyai_mcp_ctx *mcp)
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


static void mcp_startup_collect(struct fyai_mcp_ctx *mcp, fy_generic result);
static fy_generic mcp_request_params(struct fyai_mcp_ctx *mcp,
				     struct fy_generic_builder *gb,
				     fy_generic params);

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor);
static void mcp_tools_relist(struct fyai_mcp_ctx *mcp);

/*
 * The pages of a relist are gathered apart. The list in use stays whole, for
 * the calls that run meanwhile.
 */
static void mcp_tools_relist_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic result)
{
	fy_generic tools = mcp->tools, raw = mcp->tools_raw;

	mcp->tools = mcp->tools_new;
	mcp->tools_raw = mcp->tools_raw_new;
	mcp_startup_collect(mcp, result);
	mcp->tools_new = mcp->tools;
	mcp->tools_raw_new = mcp->tools_raw;
	mcp->tools = tools;
	mcp->tools_raw = raw;
}

static void mcp_tools_relist_done(struct jsonrpc_request *req, void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	fy_generic result = jsonrpc_request_result(req);
	bool ok = jsonrpc_request_ok(req), more = false;
	char *cursor = NULL;

	if (ok) {
		mcp_tools_relist_collect(mcp, result);
		cursor = strdup(fy_get(result, "nextCursor", ""));
		ok = cursor != NULL;
	}
	jsonrpc_request_destroy(req);
	mcp->tools_relist = NULL;
	if (ok && *cursor) {
		more = mcp_tools_relist_submit(mcp, cursor);
		ok = more;
	}
	free(cursor);
	if (more)
		return;
	if (ok) {
		mcp->tools = mcp->tools_new;
		mcp->tools_raw = mcp->tools_raw_new;
		if (mcp->events_supported)
			mcp_actions_apply(mcp);
		if (mc->cfg->mcp_logging)
			(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp",
				fy_mapping("event", "tools_changed", "server",
					   mcp->name, "tools",
					   (long long)fy_len(mcp->tools)));
		fyai_mcp_publish_tools(fyai_mcp_state_ctx(mc));
		(void)fyai_request_state_apply(fyai_mcp_state_ctx(mc));
	} else
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
	mcp->tools_new = mcp->tools_raw_new = fy_invalid;
	if (mcp->tools_dirty)
		mcp_tools_relist(mcp);
}

static bool mcp_tools_relist_submit(struct fyai_mcp_ctx *mcp,
				    const char *cursor)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	fy_generic params;

	if (!gb)
		return false;
	params = cursor ? fy_mapping(gb, "cursor", cursor) : fy_map_empty;
	params = mcp_request_params(mcp, gb, params);
	mcp->tools_relist = jsonrpc_request_submit(mcp->conn, "tools/list",
		params, jsonrpc_conn_next_id(mcp->conn), false,
		mcp_tools_relist_done, mcp);
	return mcp->tools_relist != NULL;
}

/* The server changed its tools: list them again, from the first page. */
static void mcp_tools_relist(struct fyai_mcp_ctx *mcp)
{
	if (mcp->state != MCP_SRV_READY)
		return;
	/* The pages in flight can be of the list before this change. */
	mcp->tools_dirty = mcp->tools_relist != NULL;
	if (mcp->tools_relist)
		return;
	mcp->tools_new = fy_seq_empty;
	mcp->tools_raw_new = fy_invalid;
	if (!mcp_tools_relist_submit(mcp, NULL))
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
			       "MCP server '%s' changed its tools, but they "
			       "could not be listed; the old ones stay",
			       mcp->name);
}

/* Release what the event source holds, before the connection goes. */
static void mcp_decisions_release(struct fyai_mcp_ctx *mcp);

static void mcp_channel_close(struct fyai_mcp_ctx *mcp);

/*
 * Release connection-scoped event state. When @keep is true (attached source
 * entering its grace period), preserve the cursor, seen IDs, and counters.
 */
static void mcp_events_release_keep(struct fyai_mcp_ctx *mcp, bool keep)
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

static void mcp_events_release(struct fyai_mcp_ctx *mcp)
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
static bool mcp_action_bound(struct fyai_mcp_ctx *mcp, const char *tool)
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
static void mcp_actions_apply(struct fyai_mcp_ctx *mcp)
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
	__attribute__((format(printf, 1, 2)));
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
static fy_generic mcp_action_args(struct fyai_mcp_ctx *mcp,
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
static void mcp_event_answered(struct fyai_mcp *mc, const char *server,
			       const char *id)
{
	struct fyai_mcp_ctx *mcp = mcp_find_server(mc, server);

	if (mcp)
		fyai_evcore_answered(&mcp->ev, id);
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
	struct fyai_mcp_ctx *mcp;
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

static void mcp_decisions_release(struct fyai_mcp_ctx *mcp)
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

static const struct fyai_evcore_ops mcp_ev_ops = {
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

/*
 * The roots of a server: the paths of its configuration, or the directory
 * that fyai runs in. Each one is a file: URI of the absolute path.
 */
static fy_generic mcp_roots(struct fyai_mcp_ctx *mcp,
			    struct fy_generic_builder *gb)
{
	fy_generic list = fy_seq_empty, item;
	char cwd[PATH_MAX], real[PATH_MAX];
	const char *path, *base;

	if (fy_is_sequence(mcp->roots)) {
		fy_foreach(item, mcp->roots) {
			path = fy_castp(&item, "");
			if (!realpath(path, real))
				continue;
			base = strrchr(real, '/');
			base = base && base[1] ? base + 1 : real;
			list = fy_append(gb, list, fy_mapping(gb,
				"uri", fy_sprintfa("file://%s", real),
				"name", base));
		}
		return list;
	}
	if (!getcwd(cwd, sizeof(cwd)))
		return list;
	base = strrchr(cwd, '/');
	base = base && base[1] ? base + 1 : cwd;
	return fy_sequence(gb, fy_mapping(gb,
		"uri", fy_sprintfa("file://%s", cwd), "name", base));
}

/* A form that a server asked and the user has not answered yet. */
struct mcp_elicit {
	struct mcp_elicit *next;
	struct fyai_mcp_ctx *mcp;
	struct fy_generic_builder *gb;	/* holds @id and @schema */
	fy_generic id;		/* of the request */
	fy_generic schema;	/* its requestedSchema */
	/* An input request of a call (MRTR): the result goes to @cb. */
	void (*cb)(void *data, const char *key, fy_generic result);
	void *cbdata;
	char *key;
	char *url;		/* URL mode: the page that the user may open */
};

/* A builder for what one object keeps across turns of the loop. */
static struct fy_generic_builder *mcp_object_builder(struct fyai_mcp *mc)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;

	gb = fy_generic_builder_create(&cfg);
	fyai_diag_check(mc->diag, gb, err,
			 "could not create the builder of an MCP request");
	return gb;
err:
	return NULL;
}

static void mcp_elicit_free(struct mcp_elicit *e)
{
	if (e->gb)
		fy_generic_builder_destroy(e->gb);
	free(e->key);
	free(e->url);
	free(e);
}

/* A waiting elicitation of the request @id, or NULL with a diagnostic. */
static struct mcp_elicit *mcp_elicit_new(struct fyai_mcp_ctx *mcp,
					 fy_generic id, const char *key)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct mcp_elicit *e;

	e = calloc(1, sizeof(*e));
	fyai_diag_check(mc->diag, e, err,
			 "MCP server '%s': out of memory for its question",
			 mcp->name);
	e->mcp = mcp;
	e->id = fy_invalid;
	e->schema = fy_invalid;
	e->gb = mcp_object_builder(mc);
	if (!e->gb)
		goto err;
	if (fy_is_valid(id))
		e->id = fy_gb_internalize(e->gb, id);
	if (key) {
		e->key = strdup(key);
		fyai_diag_check(mc->diag, e->key, err,
				 "MCP server '%s': out of memory for its question",
				 mcp->name);
	}
	return e;
err:
	if (e)
		mcp_elicit_free(e);
	return NULL;
}

static void mcp_elicit_unlink(struct mcp_elicit *e)
{
	struct mcp_elicit **link;

	for (link = &e->mcp->elicits; *link; link = &(*link)->next)
		if (*link == e) {
			*link = e->next;
			return;
		}
}

/* Only https, or http to this host, may be opened for a server. */
static bool mcp_url_allowed(const char *url)
{
	static const char * const loopback[] = {
		"127.0.0.1", "localhost", "[::1]",
	};
	const char *host;
	size_t len, hlen, i;
	bool https;

	https = !strncmp(url, "https://", 8);
	if (!https && strncmp(url, "http://", 7))
		return false;
	host = url + (https ? 8 : 7);
	len = strcspn(host, "/?#");
	/* User information can make one host look like another. */
	if (!len || memchr(host, '@', len))
		return false;
	if (https)
		return true;
	/* The whole host must be a loopback name, with an optional port. */
	for (i = 0; i < ARRAY_SIZE(loopback); i++) {
		hlen = strlen(loopback[i]);
		if (len < hlen || strncmp(host, loopback[i], hlen))
			continue;
		if (len == hlen)
			return true;
		if (host[hlen] == ':' &&
		    strspn(host + hlen + 1, "0123456789") == len - hlen - 1)
			return true;
	}
	return false;
}

/*
 * The result of a URL elicitation: option 0 opens the page (the consent),
 * option 1 declines, anything else cancels. @open is false in batch mode.
 */
static fy_generic mcp_url_result(struct fy_generic_builder *gb, const char *url,
				 const struct fyai_ask_reply *replies,
				 size_t n, bool open)
{
	if (!replies || !n || !(replies[0].selected & 3u))
		return fy_mapping(gb, "action", "cancel");
	if (replies[0].selected & 2u)
		return fy_mapping(gb, "action", "decline");
	if (open)
		fyai_oauth_open_browser(fyai_host_open_url_program(), url);
	return fy_mapping(gb, "action", "accept");
}

/* The user answered, or nobody can: send the result of elicitation/create. */
static void mcp_elicit_done(void *user, const struct fyai_ask_reply *replies,
			    size_t n)
{
	struct mcp_elicit *e = user;
	struct fyai_mcp_ctx *mcp = e->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);
	char why[256];
	fy_generic result;
	void (*cb)(void *, const char *, fy_generic);
	void *cbdata;
	char *key;

	why[0] = '\0';
	mcp_elicit_unlink(e);
	if (gb && mcp->conn) {
		if (e->url)
			result = mcp_url_result(gb, e->url, replies, n, true);
		else
			result = replies ? mcp_elicit_result(gb, e->schema,
					replies, n, why, sizeof(why)) :
				 fy_mapping(gb, "action", "decline");
		if (*why)
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': the form was not sent: %s",
				       mcp->name, why);
		if (e->cb) {
			cb = e->cb;
			cbdata = e->cbdata;
			key = e->key;
			e->key = NULL;
			/* @result can borrow from @e until @cb took it. */
			cb(cbdata, key, result);
			free(key);
			mcp_elicit_free(e);
			return;
		}
		if (jsonrpc_conn_respond(mcp->conn, e->id, result, fy_invalid))
			fyai_diag_type(mc->diag, FYAIET_WARNING,
				       "MCP server '%s': the answer of the user "
				       "could not be sent", mcp->name);
	}
	mcp_elicit_free(e);
}

/* Take back the forms of a server that goes away. */
static void mcp_elicit_release(struct fyai_mcp_ctx *mcp)
{
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mcp_owner(mcp));
	struct mcp_elicit *e;

	while ((e = mcp->elicits)) {
		mcp->elicits = e->next;
		fyai_ask_close(ctx, e);
		mcp_elicit_free(e);
	}
}

/* Take back the forms that the call @cbdata waits for. */
static void mcp_elicit_close_for(struct fyai_mcp_ctx *mcp, void *cbdata)
{
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mcp_owner(mcp));
	struct mcp_elicit **link = &mcp->elicits, *e;

	while ((e = *link)) {
		if (e->cbdata != cbdata || !e->cb) {
			link = &e->next;
			continue;
		}
		*link = e->next;
		fyai_ask_close(ctx, e);
		mcp_elicit_free(e);
	}
}

/*
 * A terminal with --answer values: each question takes the next one, as
 * ask_user does. The answer is at once.
 */
static fy_generic mcp_elicit_canned(struct fyai_mcp_ctx *mcp, fy_generic schema,
				    fy_generic questions,
				    struct fy_generic_builder *gb)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX] = { 0 };
	fy_generic question, result;
	const char *a;
	char why[256];
	size_t n = 0;

	why[0] = '\0';
	fy_foreach(question, questions) {
		if (ctx->turn->answer_next >= ctx->cfg->answer_count)
			break;
		a = ctx->cfg->answers[ctx->turn->answer_next++];
		fyai_report(ctx, "MCP server %s asks: %s\n> %s\n", mcp->name,
			    fy_get(question, "header", ""), a ? a : "");
		if (fyai_ask_reply_from_line(question, a ? a : "", &replies[n]))
			break;
		n++;
	}
	if (n != fy_len(questions)) {
		fyai_ask_replies_free(replies, n);
		return fy_mapping(gb, "action", "decline");
	}
	result = mcp_elicit_result(gb, schema, replies, n, why, sizeof(why));
	fyai_ask_replies_free(replies, n);
	if (*why)
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s': the form was not sent: %s",
			       mcp->name, why);
	return result;
}

/* URL mode: show the address, and ask for the consent to open it. */
static fy_generic mcp_elicit_url(struct fyai_mcp_ctx *mcp, fy_generic params,
				 fy_generic id, struct fy_generic_builder *gb,
				 void (*cb)(void *, const char *, fy_generic),
				 void *cbdata, const char *key)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);
	const char *url = fy_get(params, "url", "");
	const char *message = fy_get(params, "message", "");
	struct fyai_ask_reply reply = { 0 };
	fy_generic questions, result;
	struct mcp_elicit *e;
	const char *a;
	fy_generic open, decline, options;

	if (!mcp_url_allowed(url)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked to open '%.80s', which "
			       "is not an https address: declined", mcp->name,
			       url);
		return fy_mapping(gb, "action", "decline");
	}
	open = fy_mapping(gb, "id", "open", "label", "Open it");
	decline = fy_mapping(gb, "id", "decline", "label", "Decline");
	options = fy_sequence(gb, open, decline);
	questions = fy_mapping(gb,
		"id", "open", "header", "Open page",
		"question", fy_sprintfa("MCP server %s asks you to open this "
					"page: %s\n\n%s", mcp->name, url,
					message),
		"multi_select", false, "options", options);
	questions = fy_sequence(gb, questions);
	if (ctx->turn->answer_next < ctx->cfg->answer_count) {
		/* Batch mode: the value of --answer is the consent; no page. */
		a = ctx->cfg->answers[ctx->turn->answer_next++];
		fyai_report(ctx, "MCP server %s asks you to open %s\n> %s\n",
			    mcp->name, url, a ? a : "");
		if (fyai_ask_reply_from_line(fy_get_at(questions, 0),
					     a ? a : "", &reply))
			return fy_mapping(gb, "action", "decline");
		result = mcp_url_result(gb, url, &reply, 1, false);
		fyai_ask_replies_free(&reply, 1);
		return result;
	}
	e = mcp_elicit_new(mcp, id, key);
	if (!e)
		return fy_mapping(gb, "action", "decline");
	e->cb = cb;
	e->cbdata = cbdata;
	e->url = strdup(url);
	e->next = mcp->elicits;
	mcp->elicits = e;
	if (!e->url || fyai_ask_open(ctx, questions, mcp->name,
				     mcp_elicit_done, e)) {
		mcp_elicit_unlink(e);
		mcp_elicit_free(e);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked to open a page, and the "
			       "question could not be shown: declined",
			       mcp->name);
		return fy_mapping(gb, "action", "decline");
	}
	if (!cb)
		jsonrpc_conn_defer(mcp->conn);
	return fy_invalid;
}

/*
 * elicitation/create. A form goes to the user through the questions of
 * ask_user. When nobody can answer (no display, a sub-agent), the answer is
 * decline. Returns invalid when the answer comes later.
 */
static fy_generic mcp_elicit_create(struct fyai_mcp_ctx *mcp, fy_generic params,
				    fy_generic id, struct fy_generic_builder *gb,
				    void (*cb)(void *, const char *, fy_generic),
				    void *cbdata, const char *key)
{
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_ctx *ctx = fyai_mcp_state_ctx(mc);
	const char *mode = fy_get(params, "mode", "form");
	fy_generic schema = fy_get(params, "requestedSchema", fy_invalid);
	fy_generic questions;
	struct mcp_elicit *e;
	char why[256];

	if (fyai_agent_delegated(ctx) || (strcmp(mode, "form") &&
					  strcmp(mode, "url")))
		return fy_mapping(gb, "action", "decline");
	if (!strcmp(mode, "url"))
		return mcp_elicit_url(mcp, params, id, gb, cb, cbdata, key);
	questions = mcp_elicit_questions(gb, mcp->name,
			fy_get(params, "message", ""), schema, why, sizeof(why));
	if (fy_is_invalid(questions)) {
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked a form that fyai cannot "
			       "show: %s", mcp->name, why);
		return fy_mapping(gb, "action", "decline");
	}
	if (ctx->turn->answer_next < ctx->cfg->answer_count)
		return mcp_elicit_canned(mcp, schema, questions, gb);
	e = mcp_elicit_new(mcp, id, key);
	if (!e)
		return fy_mapping(gb, "action", "decline");
	e->cb = cb;
	e->cbdata = cbdata;
	e->schema = fy_gb_internalize(e->gb, schema);
	e->next = mcp->elicits;
	mcp->elicits = e;
	if (fyai_ask_open(ctx, questions, mcp->name, mcp_elicit_done, e)) {
		mcp_elicit_unlink(e);
		mcp_elicit_free(e);
		fyai_diag_type(mc->diag, FYAIET_WARNING,
			       "MCP server '%s' asked the user, and nobody can "
			       "answer: declined", mcp->name);
		return fy_mapping(gb, "action", "decline");
	}
	if (!cb)
		jsonrpc_conn_defer(mcp->conn);
	return fy_invalid;
}

/* A progress notice of a call: logged; it does not extend the deadline. */
static void mcp_progress(struct fyai_mcp_ctx *mcp, fy_generic params)
{
	struct fyai_mcp *mc = mcp_owner(mcp);

	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp",
			fy_null_filtered_mapping("event", "progress",
				"server", mcp->name,
				"progress", fy_get(params, "progress", 0.0),
				"total", fy_get(params, "total", fy_invalid),
				"message", fy_get(params, "message", "")));
}

/* What a stdio server sends fyai unasked: events, their kinds, and ping. */
static fy_generic mcp_serve(struct jsonrpc_conn *conn, const char *method,
			    fy_generic params, fy_generic id, void *userdata,
			    fy_generic *errorp)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fy_generic_builder *gb = fyai_transient_get(mc->transient);

	(void)conn;
	if (!strcmp(method, "ping"))
		return fy_map_empty;
	if (!strcmp(method, MCP_CHANNEL_NOTIFY) && fy_is_invalid(id)) {
		mcp_channel_message(mcp, params);
		return fy_invalid;
	}
	if (!strcmp(method, "notifications/tools/list_changed")) {
		mcp_tools_relist(mcp);
		return fy_invalid;
	}
	if (!strcmp(method, "notifications/progress")) {
		mcp_progress(mcp, params);
		return fy_invalid;
	}
	if (gb && !strcmp(method, "roots/list"))
		return fy_mapping(gb, "roots", mcp_roots(mcp, gb));
	if (gb && !strcmp(method, "elicitation/create") && fy_is_valid(id))
		return mcp_elicit_create(mcp, params, id, gb, NULL, NULL, NULL);
	/* A channel has no events/ methods, whatever it sends. */
	if (mcp->events_supported && !mcp_channel_active(mcp->channel) &&
	    !strcmp(method, "notifications/events/list_changed")) {
		mcp_events_relist(mcp);
		return fy_invalid;
	}
	/* Any other notification is ignored; any other request is unknown. */
	if (fy_is_valid(id) && gb)
		*errorp = fy_mapping(gb, "code", -32601LL,
				     "message", "method not found");
	return fy_invalid;
}

enum mcp_oauth_discovery_state {
	MCP_OD_RESOURCE,
	MCP_OD_AUTHORIZATION_SERVER,
	MCP_OD_REGISTER,
	MCP_OD_AUTHORIZE,
	MCP_OD_EXCHANGE,	/* the identity provider of an enterprise */
	MCP_OD_TOKEN,
	MCP_OD_COMPLETED,
	MCP_OD_FAILED,
	MCP_OD_CANCELLED,
};

/*
 * OAuth discovery is a child state machine of MCP startup:
 *
 *   RESOURCE -> AUTHORIZATION_SERVER -> REGISTER -> COMPLETED
 *      |                 |                 |
 *      +------ error ----+-----------------+-------------------> FAILED
 *      +------ teardown --------------------------------------> CANCELLED
 *
 * Each request is submitted to the context curl multi handle. No transition
 * pumps the loop itself. The startup object remains parked while discovery
 * owns the current transfer and resumes only from the completion callback.
 */
struct mcp_oauth_discovery {
	struct fyai_mcp_ctx *mcp;
	struct mcp_startup *startup;
	struct fyai_curl_transfer *transfer;
	CURL *curl;
	struct fyai_buf response;
	struct curl_slist *headers;
	struct fyai_oauth_flow *flow;
	struct fyai_oauth_pkce pkce;
	char *url;
	char *body;
	char *redirect;
	/* The metadata URLs to try, in order, for the current document. */
	char *cand[FYAI_MCP_OAUTH_CANDIDATES_MAX];
	size_t ncand, icand;
	enum mcp_oauth_discovery_state state;
	/* The headers of the request in flight, with its DPoP proof. */
	struct curl_slist *send_headers;
	bool nonce_retried;	/* use_dpop_nonce was answered once */
	/*
	 * The server has no resource metadata: its metadata, or the default
	 * endpoints, are at the root (2025-03-26).
	 */
	bool root_fallback;
	/* A save that waits for the store lock, and what follows it. */
	struct fyai_event_source *save_timer;
	void (*save_next)(struct mcp_oauth_discovery *od);
	const char *save_fail;
};

static void mcp_oauth_discovery_drop_http(struct mcp_oauth_discovery *od)
{
	if (od->transfer) {
		fyai_curl_transfer_destroy(od->transfer);
		od->transfer = NULL;
	}
	curl_easy_cleanup(od->curl);
	od->curl = NULL;
	free(od->response.data);
	memset(&od->response, 0, sizeof(od->response));
	curl_slist_free_all(od->headers);
	od->headers = NULL;
	curl_slist_free_all(od->send_headers);
	od->send_headers = NULL;
	free(od->url);
	od->url = NULL;
	free(od->body);
	od->body = NULL;
}

static void mcp_oauth_discovery_destroy(struct mcp_oauth_discovery *od)
{
	if (!od)
		return;
	mcp_oauth_discovery_drop_http(od);
	fyai_mcp_oauth_urls_free(od->cand, od->ncand);
	fyai_event_source_remove(od->save_timer);
	od->save_timer = NULL;
	if (od->flow) {
		fyai_oauth_flow_finish(od->flow, false);
		fyai_oauth_flow_destroy(od->flow);
	}
	fyai_oauth_pkce_cleanup(&od->pkce);
	free(od->redirect);
	if (od->mcp && od->mcp->oauth_discovery == od)
		od->mcp->oauth_discovery = NULL;
	free(od);
}

#define MCP_OAUTH_STEPUPS_MAX	2

/* Add the scopes of @more (space separated) to the scope hint, once each. */
static char *mcp_scope_union(const char *have, const char *more)
{
	struct fyai_buf b = { 0 };
	char *copy = strdup(more), *save = NULL, *tok;

	if (!copy)
		return NULL;
	(void)fyai_buf_append(&b, have);
	for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
		const char *at = have;
		size_t n = strlen(tok);
		bool found = false;

		for (; (at = strstr(at, tok)); at += n)
			if ((at == have || at[-1] == ' ') &&
			    (!at[n] || at[n] == ' ')) {
				found = true;
				break;
			}
		if (!found) {
			if (b.len)
				(void)fyai_buf_append(&b, " ");
			(void)fyai_buf_append(&b, tok);
		}
	}
	free(copy);
	return b.data ? b.data : strdup("");
}

/* Remember the scopes of a step-up; each authorization asks for them. */
static void mcp_oauth_hint_union(struct fyai_mcp_ctx *mcp, const char *more)
{
	char *u = mcp_scope_union(mcp->oauth_stepup ? mcp->oauth_stepup : "",
				  more);

	if (!u)
		return;
	free(mcp->oauth_stepup);
	mcp->oauth_stepup = u;
}

/* Keep @scope (malloc'd, may be NULL) as the scope hint of the server. */
static void mcp_oauth_hint_set(struct fyai_mcp_ctx *mcp, char *scope)
{
	if (!scope)
		return;
	free(mcp->oauth_scope_hint);
	mcp->oauth_scope_hint = scope;
}

static char *mcp_oauth_resource_url(const char *endpoint)
{
	CURLU *url;
	char *scheme;
	char *host;
	char *port;
	char *path;
	char *out;

	url = curl_url();
	scheme = NULL;
	host = NULL;
	port = NULL;
	path = NULL;
	out = NULL;
	if (!url || curl_url_set(url, CURLUPART_URL, endpoint, 0) ||
	    curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) ||
	    curl_url_get(url, CURLUPART_HOST, &host, 0))
		goto out;
	(void)curl_url_get(url, CURLUPART_PORT, &port, 0);
	(void)curl_url_get(url, CURLUPART_PATH, &path, 0);
	if (asprintf(&out, "%s://%s%s%s/"
		     ".well-known/oauth-protected-resource%s",
		     scheme, host, port ? ":" : "", port ? port : "",
		     path && strcmp(path, "/") ? path : "") < 0)
		out = NULL;
out:
	curl_free(scheme);
	curl_free(host);
	curl_free(port);
	curl_free(path);
	curl_url_cleanup(url);
	return out;
}

static int mcp_oauth_discovery_submit(struct mcp_oauth_discovery *od);
static int mcp_oauth_authorize_start(struct mcp_oauth_discovery *od);
static int mcp_oauth_grant_start(struct mcp_oauth_discovery *od);
static int mcp_oauth_token_grant(struct mcp_oauth_discovery *od,
				 const char *assertion);
static void mcp_oauth_refresh_schedule(struct fyai_mcp_ctx *mcp);

static char *mcp_oauth_store_name(struct fyai_mcp_ctx *mcp)
{
	return strdup(fy_sprintfa("mcp-auth-%s.json", mcp->name));
}

/* The method as the refresh and the stored token take it. */
static enum fyai_mcp_oauth_client_auth
mcp_token_client_auth(enum mcp_token_auth_method method)
{
	switch (method) {
	case MCP_TOKEN_AUTH_POST:
		return FYAI_MCP_CLIENT_POST;
	case MCP_TOKEN_AUTH_BASIC:
		return FYAI_MCP_CLIENT_BASIC;
	case MCP_TOKEN_AUTH_KEY:
		return FYAI_MCP_CLIENT_KEY;
	case MCP_TOKEN_AUTH_NONE:
	case MCP_TOKEN_AUTH_AUTO:
		break;
	}
	return FYAI_MCP_CLIENT_NONE;
}

static const char *mcp_token_auth_name(enum mcp_token_auth_method method)
{
	return fyai_mcp_oauth_client_auth_name(mcp_token_client_auth(method));
}

static enum mcp_token_auth_method mcp_token_auth_parse(const char *name)
{
	if (!strcmp(name, "client_secret_post"))
		return MCP_TOKEN_AUTH_POST;
	if (!strcmp(name, "client_secret_basic"))
		return MCP_TOKEN_AUTH_BASIC;
	return MCP_TOKEN_AUTH_NONE;
}

/*
 * How a client authenticates at the token endpoint of the metadata @doc. A
 * client with a secret uses it; a client that registers prefers to be public,
 * and takes a secret from a server that admits no other way.
 */
static enum mcp_token_auth_method mcp_oauth_pick_auth(fy_generic doc,
						      bool secret)
{
	fy_generic list, item;
	bool none = false, post = false, basic = false;

	list = fy_get(doc, "token_endpoint_auth_methods_supported", fy_invalid);
	if (!fy_is_sequence(list))
		return secret ? MCP_TOKEN_AUTH_POST : MCP_TOKEN_AUTH_NONE;
	fy_foreach(item, list) {
		none = none || fy_equal(item, "none");
		post = post || fy_equal(item, "client_secret_post");
		basic = basic || fy_equal(item, "client_secret_basic");
	}
	if (!secret && (none || (!post && !basic)))
		return MCP_TOKEN_AUTH_NONE;
	return post ? MCP_TOKEN_AUTH_POST :
	       basic ? MCP_TOKEN_AUTH_BASIC : MCP_TOKEN_AUTH_NONE;
}

static int mcp_oauth_store_load(struct fyai_mcp_ctx *mcp)
{
	struct fy_generic_builder *gb;
	fy_generic doc;
	const char *issuer;
	const char *client_id;
	const char *scopes;
	const char *resource;
	const char *pem_text;
	char *name;
	char *text;

	name = mcp_oauth_store_name(mcp);
	if (!name)
		return -1;
	text = fyai_auth_store_read(fyai_mcp_state_ctx(mcp_owner(mcp)), name);
	free(name);
	if (!text)
		return 0;
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	doc = parse_json_string(gb, text);
	free(text);
	if (!fy_is_mapping(doc))
		return -1;
	issuer = fy_get(doc, "issuer", "");
	if (strcmp(issuer, mcp->oauth_issuer)) {
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_DEBUG,
			"MCP %s ignored OAuth cache: issuer changed",
			mcp->name);
		return 0;
	}
	client_id = fy_get(doc, "client_id", "");
	scopes = fy_get(doc, "scopes", "");
	resource = fy_get(doc, "resource", "");
	if (strcmp(resource, mcp->oauth_resource)) {
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_DEBUG,
			"MCP %s ignored OAuth cache: resource changed",
			mcp->name);
		return 0;
	}
	if (mcp->oauth_client_configured &&
	    (strcmp(client_id, mcp->oauth_client_id) ||
	     strcmp(scopes, mcp->oauth_scopes ? mcp->oauth_scopes : ""))) {
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_DEBUG,
			"MCP %s ignored OAuth cache: client changed",
			mcp->name);
		return 0;
	}
	if (!mcp->oauth_client_configured) {
		mcp_oauth_secret_free(&mcp->oauth_client_secret);
		mcp->oauth_client_id = mcp_keep(mcp_owner(mcp), client_id);
		mcp->oauth_client_secret =
			strdup(fy_get(doc, "client_secret", ""));
		if (!mcp->oauth_client_id || !mcp->oauth_client_secret)
			return -1;
		mcp->oauth_token_auth_method = mcp_token_auth_parse(
				fy_get(doc, "auth_method", "none"));
	}
	free(mcp->oauth_access_token);
	free(mcp->oauth_refresh_token);
	mcp->oauth_access_token = strdup(fy_get(doc, "access_token", ""));
	mcp->oauth_refresh_token = strdup(fy_get(doc, "refresh_token", ""));
	mcp->oauth_expires_at = (time_t)fy_get(doc, "expires_at", 0LL);
	if (!mcp->oauth_access_token || !mcp->oauth_refresh_token)
		return -1;
	/* A bound token is of use only with the key that it was bound to. */
	pem_text = fy_get(doc, "dpop_key", "");
	if (*pem_text && mcp->dpop != MCP_DPOP_DISABLED) {
		EVP_PKEY_free(mcp->dpop_key);
		mcp->dpop_key = fyai_jose_key_load(pem_text);
	}
	mcp->oauth_token_type = !strcmp(fy_get(doc, "token_type", ""), "DPoP") ?
		MCP_TOKEN_DPOP : MCP_TOKEN_BEARER;
	if (mcp->oauth_token_type == MCP_TOKEN_DPOP && !mcp->dpop_key) {
		mcp_oauth_secret_free(&mcp->oauth_access_token);
		mcp_oauth_secret_free(&mcp->oauth_refresh_token);
		mcp->oauth_expires_at = 0;
		mcp->oauth_token_type = MCP_TOKEN_BEARER;
	}
	return 0;
}

static int mcp_oauth_store_save(struct fyai_mcp_ctx *mcp)
{
	struct fy_generic_builder *gb;
	fy_generic doc;
	const char *json;
	char *name;
	int lockfd;
	char *pem;
	int rc;

	pem = mcp->dpop_key ? fyai_jose_key_pem(mcp->dpop_key) : NULL;
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	doc = fy_mapping(gb,
		"server", mcp->name,
		"issuer", mcp->oauth_issuer,
		"resource", mcp->oauth_resource,
		"client_id", mcp->oauth_client_id ?
			mcp->oauth_client_id : "",
		"client_secret", mcp->oauth_client_secret ?
			(mcp->oauth_client_configured ? "" :
			 mcp->oauth_client_secret) : "",
		"scopes", mcp->oauth_scopes ? mcp->oauth_scopes : "",
		"auth_method", mcp_token_auth_name(mcp->oauth_token_auth_method),
		"token_type", mcp->oauth_token_type == MCP_TOKEN_DPOP ?
			"DPoP" : "Bearer",
		"dpop_key", pem ? pem : "",
		"access_token", mcp->oauth_access_token ?
			mcp->oauth_access_token : "",
		"refresh_token", mcp->oauth_refresh_token ?
			mcp->oauth_refresh_token : "",
		"expires_at", (long long)mcp->oauth_expires_at);
	json = emit_json_string(gb, doc);
	mcp_oauth_secret_free(&pem);
	if (!json)
		return -1;
	lockfd = fyai_auth_store_lock(fyai_mcp_state_ctx(mcp_owner(mcp)), true);
	if (lockfd == -2)
		return -2;
	if (lockfd < 0)
		return -1;
	name = mcp_oauth_store_name(mcp);
	if (!name) {
		fyai_auth_store_unlock(lockfd);
		return -1;
	}
	rc = fyai_auth_store_write(fyai_mcp_state_ctx(mcp_owner(mcp)), name, json);
	free(name);
	fyai_auth_store_unlock(lockfd);
	return rc;
}

static void mcp_oauth_discovery_fail(struct mcp_oauth_discovery *od,
				     const char *message)
{
	struct mcp_startup *su;
	struct fyai_mcp_ctx *mcp;
	struct fyai_mcp *mc;

	su = od->startup;
	mcp = od->mcp;
	mc = mcp_owner(mcp);
	od->state = MCP_OD_FAILED;
	mcp_set_error(mcp, "OAuth discovery: %s", message);
	fyai_diag_type(mc->diag, FYAIET_ERROR, "MCP server '%s' OAuth discovery failed: %s",
		   od->mcp->name, message);
	if (mcp->recovering) {
		mcp->recovering = false;
		mcp->state = MCP_SRV_FAILED;
		mcp_oauth_discovery_destroy(od);
		fyai_diag_type(mc->diag, FYAIET_WARNING, "MCP server '%s' is unavailable", mcp->name);
		return;
	}
	if (!su) {
		mcp->oauth_expires_at = time(NULL) + 60;
		mcp_oauth_discovery_destroy(od);
		mcp_oauth_refresh_schedule(mcp);
		return;
	}
	mcp_oauth_discovery_destroy(od);
	mcp_startup_settle(su, MCP_SRV_FAILED);
}

/*
 * auth_token names an owned copy of the access token, not the builder of the
 * process: a secret is not interned. The new copy is named before the old one
 * is cleared; a request copies the token into its header when it is sent.
 */
static int mcp_oauth_bearer_set(struct fyai_mcp_ctx *mcp, const char *token)
{
	char *fresh, *old;

	fresh = strdup(token ? token : "");
	if (!fresh)
		return -1;
	old = mcp->oauth_bearer;
	mcp->oauth_bearer = fresh;
	mcp->auth_token = fresh;
	mcp_oauth_secret_free(&old);
	return 0;
}

static void mcp_oauth_resume(struct mcp_oauth_discovery *od)
{
	struct mcp_startup *su;
	struct fyai_mcp_ctx *mcp;

	su = od->startup;
	mcp = od->mcp;
	if (mcp_oauth_bearer_set(mcp, mcp->oauth_access_token)) {
		mcp_oauth_discovery_fail(od,
			"could not retain the OAuth access token");
		return;
	}
	mcp_oauth_discovery_destroy(od);
	mcp_oauth_refresh_schedule(mcp);
	if (su) {
		mcp_startup_enter(su, mcp_startup_first(su->mcp));
	} else if (mcp->recovering) {
		mcp->recovering = false;
		mcp->state = MCP_SRV_READY;
	}
}

static enum fyai_event_action mcp_oauth_fail_timer(const struct fyai_event *ev)
{
	struct mcp_oauth_discovery *od = ev->userdata;

	od->save_timer = NULL;
	mcp_oauth_discovery_fail(od, od->save_fail);
	return FYAIEA_CONTINUE;
}

/*
 * Fail from the callback of the redirect receiver: the flow owns the
 * connection that is being read, so it is destroyed on the next loop turn.
 * @message is a string that outlives the call.
 */
static void mcp_oauth_fail_later(struct mcp_oauth_discovery *od,
				 const char *message)
{
	od->save_fail = message;
	if (fyai_event_add_timer(fyai_loop_get(mcp_owner(od->mcp)->loop), 0, 0,
				 mcp_oauth_fail_timer, od, &od->save_timer))
		mcp_oauth_discovery_fail(od, message);
}

static void mcp_oauth_authorize_done(struct fyai_oauth_flow *flow,
				     void *userdata)
{
	struct mcp_oauth_discovery *od;
	struct fyai_mcp_ctx *mcp;
	const char *code, *iss;
	char *encoded_code;
	char *encoded_redirect;
	char *encoded_verifier;
	char *encoded_secret;
	char *encoded_client;
	char *encoded_resource;
	const char *formatted;
	int rc;

	od = userdata;
	mcp = od->mcp;
	if (fyai_oauth_flow_state(flow) != FYAI_OAUTH_GOT_CODE) {
		mcp_oauth_fail_later(od, "authorization was not completed");
		return;
	}
	iss = fyai_oauth_flow_iss(flow);
	if ((iss && strcmp(iss, mcp->oauth_issuer)) ||
	    (!iss && mcp->oauth_iss_required)) {
		mcp_oauth_fail_later(od, iss ?
			"the authorization response is from another issuer" :
			"the authorization response has no iss");
		return;
	}
	code = fyai_oauth_flow_code(flow);
	encoded_code = curl_easy_escape(NULL, code, 0);
	encoded_redirect = curl_easy_escape(NULL, od->redirect, 0);
	encoded_verifier = curl_easy_escape(NULL, od->pkce.verifier, 0);
	encoded_client = curl_easy_escape(NULL, mcp->oauth_client_id, 0);
	encoded_resource = curl_easy_escape(NULL, mcp->oauth_resource, 0);
	encoded_secret = mcp->oauth_token_auth_method == MCP_TOKEN_AUTH_POST ?
		curl_easy_escape(NULL, mcp->oauth_client_secret, 0) : NULL;
	if (!encoded_code || !encoded_redirect || !encoded_verifier ||
	    !encoded_client || !encoded_resource ||
	    (mcp->oauth_token_auth_method == MCP_TOKEN_AUTH_POST &&
	     !encoded_secret)) {
		curl_free(encoded_code);
		curl_free(encoded_redirect);
		curl_free(encoded_verifier);
		curl_free(encoded_secret);
		curl_free(encoded_client);
		curl_free(encoded_resource);
		mcp_oauth_discovery_fail(od,
			"could not encode the token exchange");
		return;
	}
	od->url = strdup(mcp->oauth_token_endpoint);
	formatted = fy_sprintfa(
		"grant_type=authorization_code&code=%s&redirect_uri=%s&"
		"client_id=%s&code_verifier=%s&resource=%s%s%s",
		encoded_code, encoded_redirect, encoded_client,
		encoded_verifier, encoded_resource,
		encoded_secret ? "&client_secret=" : "",
		encoded_secret ? encoded_secret : "");
	od->body = strdup(formatted);
	if (od->body && mcp->oauth_token_auth_method == MCP_TOKEN_AUTH_KEY) {
		struct fyai_buf b = { 0 };

		if (fyai_buf_append(&b, od->body) ||
		    fyai_mcp_form_assertion(&b, mcp->oauth_client_key,
					    mcp->oauth_client_id,
					    mcp->oauth_issuer)) {
			fyai_buf_free(&b);
			free(od->body);
			od->body = NULL;
		} else {
			free(od->body);
			od->body = b.data;
		}
	}
	curl_free(encoded_code);
	curl_free(encoded_redirect);
	curl_free(encoded_verifier);
	curl_free(encoded_secret);
	curl_free(encoded_client);
	curl_free(encoded_resource);
	if (!od->url || !od->body) {
		mcp_oauth_discovery_fail(od,
			"could not build the token exchange");
		return;
	}
	od->headers = curl_slist_append(od->headers,
		"Content-Type: application/x-www-form-urlencoded");
	if (!od->headers) {
		mcp_oauth_discovery_fail(od,
			"could not build token exchange headers");
		return;
	}
	od->state = MCP_OD_TOKEN;
	rc = mcp_oauth_discovery_submit(od);
	if (rc)
		mcp_oauth_discovery_fail(od,
			"could not submit the token exchange");
}

static char *mcp_oauth_scope_base(struct fyai_mcp_ctx *mcp)
{
	struct fy_generic_builder *gb;
	fy_generic scopes;
	fy_generic scope;
	const char *value;
	char *out;
	char *p;
	size_t len;

	if (!mcp->oauth_scopes)
		return strdup(mcp->oauth_scope_hint ? mcp->oauth_scope_hint : "");
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	scopes = parse_json_string(gb, mcp->oauth_scopes);
	if (!fy_is_sequence(scopes))
		return NULL;
	len = 1;
	fy_foreach(scope, scopes)
		len += strlen(fy_castp(&scope, "")) + 1;
	out = malloc(len);
	if (!out)
		return NULL;
	p = out;
	fy_foreach(scope, scopes) {
		value = fy_castp(&scope, "");
		if (p != out)
			*p++ = ' ';
		memcpy(p, value, strlen(value));
		p += strlen(value);
	}
	*p = '\0';
	return out;
}

/* The scope of an authorization: the base, and what step-ups asked for. */
static char *mcp_oauth_scope_param(struct fyai_mcp_ctx *mcp)
{
	char *base = mcp_oauth_scope_base(mcp), *out;

	if (!base || !mcp->oauth_stepup)
		return base;
	out = mcp_scope_union(base, mcp->oauth_stepup);
	free(base);
	return out;
}

static int mcp_oauth_receiver_start(struct mcp_oauth_discovery *od)
{
	unsigned short ports[1];
	struct fyai_oauth_params params;
	struct fyai_event_loop *el;
	unsigned short port;
	int rc;

	if (od->flow)
		return 0;
	rc = fyai_oauth_pkce_generate(&od->pkce);
	if (rc)
		return -1;
	memset(&params, 0, sizeof(params));
	ports[0] = od->mcp->oauth_client_configured ?
		od->mcp->oauth_redirect_port : 0;
	params.path = od->mcp->oauth_redirect_path ?
		od->mcp->oauth_redirect_path : "/mcp/oauth/callback";
	params.ports = ports;
	params.nports = ARRAY_SIZE(ports);
	params.state = od->pkce.state;
	params.timeout_ms = 300000;
	el = fyai_loop_get(mcp_owner(od->mcp)->loop);
	if (!el)
		return -1;
	rc = fyai_oauth_flow_start(fyai_ctx_diag(fyai_mcp_state_ctx(mcp_owner(od->mcp))), el, &params,
				   mcp_oauth_authorize_done, od, &od->flow);
	if (rc)
		return -1;
	port = fyai_oauth_flow_port(od->flow);
	if (od->mcp->oauth_redirect_host)
		od->redirect = strdup(fy_sprintfa("http://%s:%u%s",
			od->mcp->oauth_redirect_host, port,
			od->mcp->oauth_redirect_path));
	else
		od->redirect = strdup(fy_sprintfa(
			"http://127.0.0.1:%u/mcp/oauth/callback", port));
	return od->redirect ? 0 : -1;
}

static int mcp_oauth_authorize_start(struct mcp_oauth_discovery *od)
{
	const char *lead;
	char *encoded_redirect;
	char *encoded_client;
	char *encoded_scopes;
	char *scope_param;
	bool scope_nonempty;
	char *encoded_access_type;
	char *encoded_prompt;
	char *encoded_resource;
	const char *formatted;
	int rc;

	if (od->mcp->oauth_grant != MCP_GRANT_CODE)
		return mcp_oauth_grant_start(od);
	if (!od->mcp->oauth_allow_browser)
		return -2;
	mcp_oauth_discovery_drop_http(od);
	rc = mcp_oauth_receiver_start(od);
	if (rc)
		return rc;
	encoded_redirect = curl_easy_escape(NULL, od->redirect, 0);
	encoded_client = curl_easy_escape(NULL, od->mcp->oauth_client_id, 0);
	encoded_resource = curl_easy_escape(NULL, od->mcp->oauth_resource, 0);
	scope_param = mcp_oauth_scope_param(od->mcp);
	scope_nonempty = scope_param && *scope_param;
	encoded_scopes = scope_param && *scope_param ?
		curl_easy_escape(NULL, scope_param, 0) : NULL;
	encoded_access_type = od->mcp->oauth_access_type &&
		*od->mcp->oauth_access_type ?
		curl_easy_escape(NULL, od->mcp->oauth_access_type, 0) : NULL;
	encoded_prompt = od->mcp->oauth_prompt && *od->mcp->oauth_prompt ?
		curl_easy_escape(NULL, od->mcp->oauth_prompt, 0) : NULL;
	free(scope_param);
	if (!encoded_redirect || !encoded_client || !encoded_resource ||
	    ((od->mcp->oauth_scopes || od->mcp->oauth_scope_hint) &&
	     !encoded_scopes && scope_nonempty)) {
		curl_free(encoded_redirect);
		curl_free(encoded_client);
		curl_free(encoded_scopes);
		curl_free(encoded_access_type);
		curl_free(encoded_prompt);
		curl_free(encoded_resource);
		return -1;
	}
	formatted = fy_sprintfa(
		"%s?response_type=code&client_id=%s&redirect_uri=%s&"
		"code_challenge=%s&code_challenge_method=S256&state=%s"
		"&resource=%s%s%s%s%s%s%s",
		od->mcp->oauth_authorization_endpoint,
		encoded_client, encoded_redirect, od->pkce.challenge,
		od->pkce.state, encoded_resource,
		encoded_scopes ? "&scope=" : "",
		encoded_scopes ? encoded_scopes : "",
		encoded_access_type ? "&access_type=" : "",
		encoded_access_type ? encoded_access_type : "",
		encoded_prompt ? "&prompt=" : "",
		encoded_prompt ? encoded_prompt : "");
	od->url = strdup(formatted);
	curl_free(encoded_redirect);
	curl_free(encoded_client);
	curl_free(encoded_scopes);
	curl_free(encoded_access_type);
	curl_free(encoded_prompt);
	curl_free(encoded_resource);
	if (!od->url)
		return -1;
	lead = fy_sprintfa("Authorize MCP server '%s':", od->mcp->name);
	fyai_print_login_url(fyai_mcp_state_ctx(mcp_owner(od->mcp)),
			     lead ? lead : "Authorize the MCP server:",
			     "open the authorization page", od->url);
	fyai_oauth_open_browser(fyai_host_open_url_program(), od->url);
	free(od->url);
	od->url = NULL;
	od->state = MCP_OD_AUTHORIZE;
	return 0;
}

static void mcp_oauth_refresh_fail(struct fyai_mcp_ctx *mcp,
				   struct mcp_startup *su, const char *message)
{
	mcp_set_error(mcp, "OAuth refresh: %s", message);
	if (mcp->recovering) {
		mcp->recovering = false;
		mcp->state = MCP_SRV_FAILED;
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING, "MCP server '%s' is unavailable", mcp->name);
		return;
	}
	if (!su) {
		mcp->oauth_expires_at = time(NULL) + 60;
		mcp_oauth_refresh_schedule(mcp);
		return;
	}
	mcp_startup_settle(su, MCP_SRV_FAILED);
}

/* The refresh ended; take its tokens and go on as the server was going. */
static void mcp_oauth_refresh_done(struct fyai_mcp_oauth_refresh *request,
				   const struct fyai_mcp_oauth_result *res,
				   void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;
	struct mcp_startup *su = mcp->oauth_refresh_su;
	char *access, *refresh;

	/* The owner stopped it; the owner clears what it holds. */
	if (res->outcome == FYAI_MCP_OAUTH_CANCELLED)
		return;
	mcp->oauth_refresh = NULL;
	mcp->oauth_refresh_su = NULL;
	if (res->outcome == FYAI_MCP_OAUTH_FAILED) {
		fyai_mcp_oauth_refresh_destroy(request);
		mcp_oauth_refresh_fail(mcp, su, res->message ? res->message : "failed");
		return;
	}
	access = strdup(res->access_token);
	refresh = res->refresh_token && *res->refresh_token ?
		strdup(res->refresh_token) : NULL;
	fyai_mcp_oauth_refresh_destroy(request);
	if (!access || (res->refresh_token && *res->refresh_token && !refresh)) {
		mcp_oauth_secret_free(&access);
		mcp_oauth_secret_free(&refresh);
		mcp_oauth_refresh_fail(mcp, su, "out of memory");
		return;
	}
	mcp_oauth_secret_free(&mcp->oauth_access_token);
	mcp->oauth_access_token = access;
	if (refresh) {
		mcp_oauth_secret_free(&mcp->oauth_refresh_token);
		mcp->oauth_refresh_token = refresh;
	}
	mcp->oauth_expires_at = res->expires_at;
	mcp->oauth_force_refresh = false;
	mcp->oauth_force_login = false;
	if (mcp_oauth_bearer_set(mcp, mcp->oauth_access_token)) {
		mcp_oauth_refresh_fail(mcp, su,
			"could not retain the OAuth access token");
		return;
	}
	mcp_oauth_refresh_schedule(mcp);
	if (su)
		mcp_startup_enter(su, mcp_startup_first(su->mcp));
	else if (mcp->recovering) {
		mcp->recovering = false;
		mcp->state = MCP_SRV_READY;
	}
}

static int mcp_oauth_refresh_start(struct fyai_mcp_ctx *mcp,
				    struct mcp_startup *su)
{
	struct fyai_mcp_oauth_spec spec;
	char *client_pem, *dpop_pem;

	if (!mcp->oauth_refresh_token || !*mcp->oauth_refresh_token ||
	    !mcp->oauth_token_endpoint || !mcp->oauth_client_id)
		return -1;
	/* One refresh at a time: a request that is still out finishes by itself. */
	mcp_oauth_refresh_release(mcp);
	memset(&spec, 0, sizeof(spec));
	spec.server = mcp->name;
	spec.issuer = mcp->oauth_issuer;
	spec.resource = mcp->oauth_resource;
	spec.token_endpoint = mcp->oauth_token_endpoint;
	spec.client_id = mcp->oauth_client_id;
	spec.client_secret = mcp->oauth_client_secret;
	/* A configured client keeps its secret out of the record. */
	spec.store_secret = mcp->oauth_client_configured ? "" :
		mcp->oauth_client_secret;
	spec.scopes = mcp->oauth_scopes;
	spec.access_token = mcp->oauth_access_token;
	spec.refresh_token = mcp->oauth_refresh_token;
	client_pem = mcp->oauth_client_key ?
		fyai_jose_key_pem(mcp->oauth_client_key) : NULL;
	dpop_pem = mcp->dpop_key ? fyai_jose_key_pem(mcp->dpop_key) : NULL;
	spec.client_key = client_pem;
	spec.dpop_key = dpop_pem;
	spec.dpop_nonce = mcp->dpop_as_nonce;
	spec.dpop_token = mcp->oauth_token_type == MCP_TOKEN_DPOP;
	spec.auth = mcp_token_client_auth(mcp->oauth_token_auth_method);
	spec.timeout = mcp->timeout;
	mcp->oauth_refresh_su = su;
	mcp->oauth_refresh = fyai_mcp_oauth_refresh_submit(fyai_mcp_state_ctx(mcp_owner(mcp)), &spec,
			mcp_oauth_refresh_done, mcp);
	/* The request holds its own copies. */
	mcp_oauth_secret_free(&client_pem);
	mcp_oauth_secret_free(&dpop_pem);
	if (!mcp->oauth_refresh) {
		mcp->oauth_refresh_su = NULL;
		return -1;
	}
	return 0;
}

static enum fyai_event_action
mcp_oauth_refresh_timer(const struct fyai_event *ev)
{
	struct fyai_mcp_ctx *mcp;

	mcp = ev->userdata;
	mcp->oauth_refresh_timer = NULL;
	if (mcp_oauth_refresh_start(mcp, NULL)) {
		mcp->oauth_expires_at = time(NULL) + 60;
		mcp_oauth_refresh_schedule(mcp);
	}
	return FYAIEA_CONTINUE;
}

static void mcp_oauth_refresh_schedule(struct fyai_mcp_ctx *mcp)
{
	struct fyai_event_loop *el;
	time_t now;
	time_t due;
	fyai_event_ms_t delay;
	int rc;

	if (!mcp || !mcp->oauth_refresh_token ||
	    !*mcp->oauth_refresh_token || !mcp->oauth_expires_at)
		return;
	if (mcp->oauth_refresh_timer) {
		fyai_event_source_remove(mcp->oauth_refresh_timer);
		mcp->oauth_refresh_timer = NULL;
	}
	now = time(NULL);
	due = mcp->oauth_expires_at - 300;
	delay = due > now ? (fyai_event_ms_t)(due - now) * 1000 : 1;
	el = fyai_loop_get(mcp_owner(mcp)->loop);
	if (!el)
		return;
	rc = fyai_event_add_timer(el, delay, 0, mcp_oauth_refresh_timer, mcp,
				  &mcp->oauth_refresh_timer);
	if (rc)
		fyai_diag_type(mcp_owner(mcp)->diag, FYAIET_WARNING,
			"MCP %s could not schedule OAuth refresh", mcp->name);
}

/*
 * Save the record under the store lock and then run next. A lock that a
 * sibling holds is tried again by a timer: a login that the user completed is
 * not dropped for a busy store.
 */
static void mcp_oauth_save_then(struct mcp_oauth_discovery *od,
				void (*next)(struct mcp_oauth_discovery *),
				const char *fail);

static enum fyai_event_action mcp_oauth_save_timer(const struct fyai_event *ev)
{
	struct mcp_oauth_discovery *od = ev->userdata;

	od->save_timer = NULL;
	mcp_oauth_save_then(od, od->save_next, od->save_fail);
	return FYAIEA_CONTINUE;
}

static void mcp_oauth_save_then(struct mcp_oauth_discovery *od,
				void (*next)(struct mcp_oauth_discovery *),
				const char *fail)
{
	int rc;

	rc = mcp_oauth_store_save(od->mcp);
	if (rc == -2) {
		od->save_next = next;
		od->save_fail = fail;
		rc = fyai_event_add_timer(fyai_loop_get(mcp_owner(od->mcp)->loop), 50, 0,
					  mcp_oauth_save_timer, od,
					  &od->save_timer);
		if (rc)
			mcp_oauth_discovery_fail(od, fail);
		return;
	}
	if (rc) {
		mcp_oauth_discovery_fail(od, fail);
		return;
	}
	next(od);
}

static void mcp_oauth_token_saved(struct mcp_oauth_discovery *od)
{
	if (od->flow) {
		fyai_oauth_flow_finish(od->flow, true);
		fyai_oauth_flow_destroy(od->flow);
		od->flow = NULL;
	}
	mcp_oauth_resume(od);
}

static bool mcp_oauth_token_complete(struct mcp_oauth_discovery *od,
					     fy_generic doc)
{
	struct fyai_mcp_ctx *mcp = od->mcp;
	const char *access_token;
	const char *refresh_token;

	if (od->state != MCP_OD_TOKEN)
		return false;
	access_token = fy_get(doc, "access_token", "");
	refresh_token = fy_get(doc, "refresh_token", "");
	if (!*access_token) {
		mcp_oauth_discovery_fail(od,
			"token response has no access_token");
		return true;
	}
	free(mcp->oauth_access_token);
	mcp->oauth_access_token = strdup(access_token);
	if (*refresh_token) {
		free(mcp->oauth_refresh_token);
		mcp->oauth_refresh_token = strdup(refresh_token);
	}
	mcp->oauth_expires_at = time(NULL) +
		(time_t)fy_get(doc, "expires_in", 3600LL);
	mcp->oauth_token_type = mcp->dpop == MCP_DPOP_ACTIVE &&
		!strcasecmp(fy_get(doc, "token_type", ""), "DPoP") ?
		MCP_TOKEN_DPOP : MCP_TOKEN_BEARER;
	mcp->oauth_force_refresh = false;
	mcp->oauth_force_login = false;
	if (!mcp->oauth_access_token ||
	    (*refresh_token && !mcp->oauth_refresh_token)) {
		mcp_oauth_discovery_fail(od,
			"could not save OAuth tokens");
		return true;
	}
	mcp_oauth_save_then(od, mcp_oauth_token_saved,
			    "could not save OAuth tokens");
	return true;
}

static void mcp_oauth_registration_saved(struct mcp_oauth_discovery *od)
{
	int rc;

	rc = mcp_oauth_authorize_start(od);
	if (rc)
		mcp_oauth_discovery_fail(od,
			rc == -2 ?
			"browser login needs auth.allow_browser=true" :
			"could not start OAuth authorization");
}

static bool mcp_oauth_registration_complete(struct mcp_oauth_discovery *od,
						     fy_generic doc)
{
	struct fyai_mcp_ctx *mcp;
	const char *client_id;
	const char *client_secret;

	if (od->state != MCP_OD_REGISTER)
		return false;
	mcp = od->mcp;
	client_id = fy_get(doc, "client_id", "");
	client_secret = fy_get(doc, "client_secret", "");
	if (!*client_id) {
		mcp_oauth_discovery_fail(od,
			"registration response has no client_id");
		return true;
	}
	mcp_oauth_secret_free(&mcp->oauth_client_secret);
	free(mcp->oauth_access_token);
	free(mcp->oauth_refresh_token);
	mcp->oauth_client_id = mcp_keep(mcp_owner(mcp), client_id);
	mcp->oauth_client_secret = *client_secret ?
		strdup(client_secret) : NULL;
	/* The server says which method it registered; without a secret, none. */
	mcp->oauth_token_auth_method = !*client_secret ? MCP_TOKEN_AUTH_NONE :
		mcp_token_auth_parse(fy_get(doc, "token_endpoint_auth_method",
			mcp_token_auth_name(mcp->oauth_token_auth_method)));
	if (!mcp->oauth_client_id ||
	    (*client_secret && !mcp->oauth_client_secret)) {
		mcp_oauth_discovery_fail(od,
			"could not retain registered client");
		return true;
	}
	mcp_oauth_save_then(od, mcp_oauth_registration_saved,
			    "could not save registered client");
	return true;
}

/*
 * Take @issuer as the authorization server. A client and its tokens belong to
 * the server that gave them: a new one gets none of them.
 */
static void mcp_oauth_issuer_set(struct fyai_mcp_ctx *mcp, const char *issuer)
{
	if (mcp->oauth_issuer && strcmp(mcp->oauth_issuer, issuer) &&
	    !mcp->oauth_client_configured) {
		mcp_oauth_secret_free(&mcp->oauth_client_secret);
		mcp_oauth_secret_free(&mcp->oauth_access_token);
		mcp_oauth_secret_free(&mcp->oauth_refresh_token);
		mcp->oauth_client_id = NULL;
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_NONE;
		mcp->oauth_expires_at = 0;
	}
	mcp->oauth_issuer = mcp_keep(mcp_owner(mcp), issuer);
}

/* Save resource metadata and continue with authorization-server metadata. */
static void mcp_oauth_resource_complete(struct mcp_oauth_discovery *od,
					fy_generic doc)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic issuers;
	fy_generic issuer_value;
	const char *issuer;
	const char *resource;
	int rc;

	mcp = od->mcp;
	issuers = fy_get(doc, "authorization_servers", fy_invalid);
	if (!fy_is_sequence(issuers) || !fy_len(issuers)) {
		mcp_oauth_discovery_fail(od,
			"resource metadata has no authorization server");
		return;
	}
	issuer_value = fy_get_at(issuers, 0);
	issuer = fy_castp(&issuer_value, "");
	resource = fy_get(doc, "resource", "");
	if (!*resource ||
	    (!fyai_mcp_oauth_same_resource(resource, mcp->endpoint) &&
	     !fyai_mcp_oauth_root_resource(resource, mcp->endpoint, od->url))) {
		mcp_oauth_discovery_fail(od, *resource ?
			"the resource of the metadata is not this server" :
			"resource metadata has no resource identifier");
		return;
	}
	if (!mcp->oauth_scope_hint &&
	    fy_is_sequence(fy_get(doc, "scopes_supported", fy_invalid))) {
		fy_generic sc, sl = fy_get(doc, "scopes_supported", fy_invalid);
		struct fyai_buf sb = { 0 };

		fy_foreach(sc, sl) {
			if (sb.len)
				(void)fyai_buf_append(&sb, " ");
			(void)fyai_buf_append(&sb, fy_castp(&sc, ""));
		}
		mcp_oauth_hint_set(mcp, sb.data);	/* takes the buffer */
	}
	mcp_oauth_issuer_set(mcp, issuer);
	mcp->oauth_resource = mcp_keep(mcp_owner(mcp), resource);
	mcp_oauth_discovery_drop_http(od);
	fyai_mcp_oauth_urls_free(od->cand, od->ncand);
	od->ncand = fyai_mcp_oauth_issuer_urls(issuer, od->cand);
	od->icand = 0;
	od->url = od->ncand ? strdup(od->cand[0]) : NULL;
	if (!mcp->oauth_issuer || !mcp->oauth_resource || !od->url) {
		mcp_oauth_discovery_fail(od,
			"could not retain authorization server");
		return;
	}
	od->state = MCP_OD_AUTHORIZATION_SERVER;
	rc = mcp_oauth_discovery_submit(od);
	if (rc)
		mcp_oauth_discovery_fail(od,
			"could not submit authorization metadata");
}

/*
 * No resource metadata (2025-03-26): the origin of the server is the
 * authorization server. Ask for its metadata at the root. 0, or -1.
 */
static int mcp_oauth_root_start(struct mcp_oauth_discovery *od)
{
	struct fyai_mcp_ctx *mcp = od->mcp;
	char *origin, *url = NULL;

	origin = fyai_mcp_oauth_origin(mcp->endpoint);
	if (!origin)
		return -1;
	mcp_oauth_issuer_set(mcp, origin);
	mcp->oauth_resource = mcp_keep(mcp_owner(mcp), mcp->endpoint);
	if (asprintf(&url, "%s/.well-known/oauth-authorization-server",
		     origin) < 0)
		url = NULL;
	free(origin);
	mcp_oauth_discovery_drop_http(od);
	od->url = url;
	od->root_fallback = true;
	od->state = MCP_OD_AUTHORIZATION_SERVER;
	fyai_mcp_oauth_urls_free(od->cand, od->ncand);
	od->ncand = od->icand = 0;
	if (!mcp->oauth_issuer || !mcp->oauth_resource || !od->url)
		return -1;
	return mcp_oauth_discovery_submit(od);
}

/* The endpoints of a 2025-03-26 server that has no metadata. */
static fy_generic mcp_oauth_default_endpoints(struct fy_generic_builder *gb,
					      const char *origin)
{
	return fy_mapping(gb, "issuer", fy_value(gb, origin),
		"authorization_endpoint", fy_stringf(gb, "%s/authorize", origin),
		"token_endpoint", fy_stringf(gb, "%s/token", origin),
		"registration_endpoint", fy_stringf(gb, "%s/register", origin),
		"code_challenge_methods_supported", fy_sequence(gb, "S256"));
}

/* Whether the metadata lists the PKCE method S256. */
static bool mcp_oauth_has_s256(fy_generic doc)
{
	fy_generic methods = fy_get(doc, "code_challenge_methods_supported",
				    fy_invalid), m;

	if (!fy_is_sequence(methods))
		return false;
	fy_foreach(m, methods)
		if (fy_is_string(m) && !strcmp(fy_castp(&m, ""), "S256"))
			return true;
	return false;
}

static void mcp_oauth_discovery_complete(
		struct fyai_curl_transfer *transfer, void *userdata)
{
	struct mcp_oauth_discovery *od;
	struct fyai_mcp_ctx *mcp;
	struct mcp_startup *su;
	struct fy_generic_builder *gb;
	fy_generic doc, alg;
	const char *authorize;
	const char *token;
	const char *registration;
	const char *body;
	const char *message;
	CURLcode code;
	long status;
	int rc;

	od = userdata;
	mcp = od->mcp;
	code = fyai_curl_collect(transfer);
	status = 0;
	curl_easy_getinfo(od->curl, CURLINFO_RESPONSE_CODE, &status);
	od->transfer = NULL;
	fyai_curl_transfer_destroy(transfer);
	gb = fyai_transient_get(mcp_owner(mcp)->transient);
	doc = fy_invalid;
	if (code == CURLE_OK && status >= 200 && status < 300)
		doc = parse_json_string(gb, od->response.data ?
					od->response.data : "");
	if (!fy_is_mapping(doc) && (od->state == MCP_OD_RESOURCE ||
				    od->state == MCP_OD_AUTHORIZATION_SERVER) &&
	    od->icand + 1 < od->ncand) {
		/* Try the next well-known location. */
		mcp_oauth_discovery_drop_http(od);
		od->url = strdup(od->cand[++od->icand]);
		if (od->url && !mcp_oauth_discovery_submit(od))
			return;
		mcp_oauth_discovery_fail(od, "could not try the next metadata URL");
		return;
	}
	/* A server with no resource metadata is its own authorization server. */
	if (od->state == MCP_OD_RESOURCE && code == CURLE_OK && status == 404 &&
	    !mcp->oauth_resource_metadata) {
		if (mcp_oauth_root_start(od))
			mcp_oauth_discovery_fail(od,
				"could not try the metadata at the root");
		return;
	}
	if (od->state == MCP_OD_AUTHORIZATION_SERVER && od->root_fallback &&
	    code == CURLE_OK && status == 404) {
		doc = mcp_oauth_default_endpoints(gb, mcp->oauth_issuer);
		status = 200;
	}
	if (od->state == MCP_OD_TOKEN && !od->nonce_retried &&
	    mcp->dpop == MCP_DPOP_ACTIVE && (status == 400 || status == 401)) {
		doc = parse_json_string(gb, od->response.data ?
					od->response.data : "");
		if (fy_equal(fy_get(doc, "error", fy_invalid),
			     "use_dpop_nonce")) {
			/* The same request, with the nonce in its proof. */
			od->nonce_retried = true;
			curl_easy_cleanup(od->curl);
			od->curl = NULL;
			fyai_buf_free(&od->response);
			if (mcp_oauth_discovery_submit(od))
				mcp_oauth_discovery_fail(od,
					"could not send the token request again");
			return;
		}
		doc = fy_invalid;
	}
	if (code != CURLE_OK || status < 200 || status >= 300) {
		message = fy_sprintfa("metadata request failed: %s (HTTP %ld)",
				     curl_easy_strerror(code), status);
		mcp_oauth_discovery_fail(od, message);
		return;
	}
	if (!fy_is_mapping(doc)) {
		mcp_oauth_discovery_fail(od, "metadata is not a JSON object");
		return;
	}
	if (od->state == MCP_OD_RESOURCE) {
		mcp_oauth_resource_complete(od, doc);
		return;
	}
	if (od->state == MCP_OD_EXCHANGE) {
		/* The assertion is the input of the JWT bearer grant. */
		body = fy_get(doc, "access_token", "");
		if (!*body) {
			mcp_oauth_discovery_fail(od,
				"the token exchange gave no assertion");
			return;
		}
		if (mcp_oauth_token_grant(od, body))
			mcp_oauth_discovery_fail(od,
				"could not submit the token request");
		return;
	}
	if (mcp_oauth_token_complete(od, doc))
		return;
	if (mcp_oauth_registration_complete(od, doc))
		return;
	if (strcmp(fy_get(doc, "issuer", ""), mcp->oauth_issuer)) {
		mcp_oauth_discovery_fail(od,
			"the issuer of the metadata is not the one it was "
			"fetched for");
		return;
	}
	mcp->oauth_iss_required = fy_get(doc,
		"authorization_response_iss_parameter_supported", false);
	if (mcp->oauth_grant == MCP_GRANT_CODE && !mcp_oauth_has_s256(doc)) {
		mcp_oauth_discovery_fail(od,
			"authorization server does not support PKCE S256");
		return;
	}
	authorize = fy_get(doc, "authorization_endpoint", "");
	token = fy_get(doc, "token_endpoint", "");
	registration = fy_get(doc, "registration_endpoint", "");
	if ((mcp->oauth_grant == MCP_GRANT_CODE && !*authorize) || !*token) {
		mcp_oauth_discovery_fail(od,
			"authorization metadata lacks required endpoints");
		return;
	}
	mcp->oauth_authorization_endpoint = mcp_keep(mcp_owner(mcp), authorize);
	mcp->oauth_token_endpoint = mcp_keep(mcp_owner(mcp), token);
	mcp->oauth_registration_endpoint = *registration ?
		mcp_keep(mcp_owner(mcp), registration) : NULL;
	if (!mcp->oauth_authorization_endpoint || !mcp->oauth_token_endpoint) {
		mcp_oauth_discovery_fail(od, "could not retain OAuth endpoints");
		return;
	}
	/* Tokens are bound to a key when the server takes proofs of it. */
	if (mcp->dpop != MCP_DPOP_DISABLED) {
		mcp->dpop = MCP_DPOP_ALLOWED;
		fy_foreach(alg, fy_get(doc,
				"dpop_signing_alg_values_supported",
				fy_seq_empty))
			if (fy_equal(alg, "ES256"))
				mcp->dpop = MCP_DPOP_ACTIVE;
	}
	rc = mcp_oauth_store_load(mcp);
	if (rc) {
		mcp_oauth_discovery_fail(od,
			"could not load stored OAuth credentials");
		return;
	}
	if (mcp->oauth_force_login) {
		free(mcp->oauth_access_token);
		free(mcp->oauth_refresh_token);
		mcp->oauth_access_token = NULL;
		mcp->oauth_refresh_token = NULL;
		mcp->oauth_expires_at = 0;
	}
	if (mcp->dpop == MCP_DPOP_ACTIVE && !mcp->dpop_key) {
		mcp->dpop_key = fyai_jose_key_new();
		if (!mcp->dpop_key) {
			mcp_oauth_discovery_fail(od,
				"could not make the DPoP key");
			return;
		}
	}
	if (mcp->oauth_token_auth_method == MCP_TOKEN_AUTH_AUTO)
		mcp->oauth_token_auth_method = mcp_oauth_pick_auth(doc, true);
	/* A server that reads client documents needs no registration. */
	if ((!mcp->oauth_client_id || !*mcp->oauth_client_id) &&
	    mcp->oauth_client_metadata_url &&
	    fy_get(doc, "client_id_metadata_document_supported", false)) {
		mcp->oauth_client_id = mcp->oauth_client_metadata_url;
		mcp->oauth_token_auth_method = MCP_TOKEN_AUTH_NONE;
	}
	if (mcp->oauth_client_id && *mcp->oauth_client_id) {
		if (!mcp->oauth_force_refresh &&
		    mcp->oauth_access_token &&
		    *mcp->oauth_access_token &&
		    (!mcp->oauth_expires_at ||
		     mcp->oauth_expires_at > time(NULL) + 30)) {
			mcp_oauth_resume(od);
			return;
		}
		if (mcp->oauth_refresh_token &&
		    *mcp->oauth_refresh_token) {
			su = od->startup;
			mcp_oauth_discovery_destroy(od);
			rc = mcp_oauth_refresh_start(mcp, su);
			if (rc)
				mcp_startup_settle(su, MCP_SRV_FAILED);
			return;
		}
		rc = mcp_oauth_authorize_start(od);
		if (rc)
			mcp_oauth_discovery_fail(od,
				rc == -2 ?
				"browser login needs auth.allow_browser=true" :
				"could not start OAuth authorization");
		return;
	}
	if (!mcp->oauth_registration_endpoint) {
		mcp_oauth_discovery_fail(od,
			"authorization server does not support registration");
		return;
	}
	rc = mcp_oauth_receiver_start(od);
	if (rc) {
		mcp_oauth_discovery_fail(od,
			"could not start OAuth redirect receiver");
		return;
	}
	mcp->oauth_token_auth_method = mcp_oauth_pick_auth(doc, false);
	body = emit_json_string(gb, fy_mapping(gb,
		"client_name", "fyai",
		"redirect_uris", fy_sequence(gb, od->redirect),
		"grant_types", fy_sequence(gb, "authorization_code",
					   "refresh_token"),
		"response_types", fy_sequence(gb, "code"),
		"token_endpoint_auth_method",
		mcp_token_auth_name(mcp->oauth_token_auth_method),
		"application_type", "native"));
	if (!body) {
		mcp_oauth_discovery_fail(od,
			"could not build client registration");
		return;
	}
	mcp_oauth_discovery_drop_http(od);
	od->url = strdup(mcp->oauth_registration_endpoint);
	od->body = strdup(body);
	if (!od->url || !od->body) {
		mcp_oauth_discovery_fail(od,
			"could not retain client registration");
		return;
	}
	od->headers = curl_slist_append(od->headers,
					"Content-Type: application/json");
	if (!od->headers) {
		mcp_oauth_discovery_fail(od,
			"could not build client registration headers");
		return;
	}
	od->state = MCP_OD_REGISTER;
	rc = mcp_oauth_discovery_submit(od);
	if (rc)
		mcp_oauth_discovery_fail(od,
			"could not submit client registration");
}

static size_t mcp_oauth_as_header(char *buf, size_t size, size_t nitems,
				  void *userdata)
{
	struct fyai_mcp_ctx *mcp = userdata;

	fyai_dpop_nonce_header(&mcp->dpop_as_nonce, buf, size * nitems);
	return size * nitems;
}

/* The headers of a POST of @od: its own, and the proof of a token request. */
static int mcp_oauth_send_headers(struct mcp_oauth_discovery *od)
{
	struct fyai_mcp_ctx *mcp = od->mcp;
	struct curl_slist *h;
	char *proof, *line = NULL;
	int rc = 0;

	curl_slist_free_all(od->send_headers);
	od->send_headers = NULL;
	for (h = od->headers; h && !rc; h = h->next)
		rc = append_header(&od->send_headers, h->data);
	if (rc || od->state != MCP_OD_TOKEN || mcp->dpop != MCP_DPOP_ACTIVE)
		return rc;
	proof = fyai_dpop_proof(mcp->dpop_key, "POST", od->url, NULL,
				mcp->dpop_as_nonce);
	line = proof ? make_header("DPoP: ", proof) : NULL;
	rc = line ? append_header(&od->send_headers, line) : -1;
	free(proof);
	free(line);
	return rc;
}

/* Send the form @body, which this takes, to @endpoint. 0, or -1. */
static int mcp_oauth_post_form(struct mcp_oauth_discovery *od,
			       enum mcp_oauth_discovery_state state,
			       const char *endpoint, char *body)
{
	mcp_oauth_discovery_drop_http(od);
	od->body = body;
	od->url = strdup(endpoint);
	od->headers = curl_slist_append(NULL,
			"Content-Type: application/x-www-form-urlencoded");
	if (!od->body || !od->url || !od->headers)
		return -1;
	od->nonce_retried = false;
	od->state = state;
	return mcp_oauth_discovery_submit(od);
}

/*
 * The token request of the JWT bearer grant with @assertion, or of the
 * client_credentials grant without one.
 */
static int mcp_oauth_token_grant(struct mcp_oauth_discovery *od,
				 const char *assertion)
{
	struct fyai_mcp_ctx *mcp = od->mcp;
	struct fyai_buf b = { 0 };
	char *scope;
	int rc;

	scope = mcp_oauth_scope_param(mcp);
	rc = fyai_mcp_form_add(&b, "grant_type", assertion ?
			       FYAI_GRANT_JWT_BEARER :
			       FYAI_GRANT_CLIENT_CREDENTIALS) ||
	     fyai_mcp_form_add(&b, "assertion", assertion) ||
	     fyai_mcp_form_add(&b, "resource", mcp->oauth_resource) ||
	     fyai_mcp_form_add(&b, "scope", scope);
	free(scope);
	switch (mcp->oauth_token_auth_method) {
	case MCP_TOKEN_AUTH_KEY:
		rc = rc || fyai_mcp_form_add(&b, "client_id",
					     mcp->oauth_client_id) ||
		     fyai_mcp_form_assertion(&b, mcp->oauth_client_key,
					     mcp->oauth_client_id,
					     mcp->oauth_issuer);
		break;
	case MCP_TOKEN_AUTH_POST:
		rc = rc || fyai_mcp_form_add(&b, "client_id",
					     mcp->oauth_client_id) ||
		     fyai_mcp_form_add(&b, "client_secret",
				       mcp->oauth_client_secret);
		break;
	case MCP_TOKEN_AUTH_NONE:
		rc = rc || fyai_mcp_form_add(&b, "client_id",
					     mcp->oauth_client_id);
		break;
	case MCP_TOKEN_AUTH_BASIC:	/* in the Authorization header */
	case MCP_TOKEN_AUTH_AUTO:
		break;
	}
	if (rc) {
		fyai_buf_free(&b);
		return -1;
	}
	return mcp_oauth_post_form(od, MCP_OD_TOKEN, mcp->oauth_token_endpoint,
				   b.data);
}

/* The ID token of the enterprise for an assertion of this client. */
static int mcp_oauth_exchange_start(struct mcp_oauth_discovery *od)
{
	struct fyai_mcp_ctx *mcp = od->mcp;
	struct fyai_mcp *mc = mcp_owner(mcp);
	struct fyai_buf b = { 0 };
	char *token, *secret = NULL;
	int rc = -1;

	token = mcp_oauth_secret(mc, mcp->oauth_idp_token_ref);
	if (fy_is_mapping(mcp->oauth_idp_secret_ref))
		secret = mcp_oauth_secret(mc, mcp->oauth_idp_secret_ref);
	if (!token ||
	    (fy_is_mapping(mcp->oauth_idp_secret_ref) && !secret) ||
	    fyai_mcp_form_add(&b, "grant_type", FYAI_GRANT_TOKEN_EXCHANGE) ||
	    fyai_mcp_form_add(&b, "requested_token_type",
			      FYAI_TOKEN_TYPE_ID_JAG) ||
	    fyai_mcp_form_add(&b, "subject_token", token) ||
	    fyai_mcp_form_add(&b, "subject_token_type",
			      FYAI_TOKEN_TYPE_ID_TOKEN) ||
	    fyai_mcp_form_add(&b, "audience", mcp->oauth_issuer) ||
	    fyai_mcp_form_add(&b, "resource", mcp->oauth_resource) ||
	    fyai_mcp_form_add(&b, "client_id", mcp->oauth_idp_client_id) ||
	    fyai_mcp_form_add(&b, "client_secret", secret))
		fyai_buf_free(&b);
	else
		rc = mcp_oauth_post_form(od, MCP_OD_EXCHANGE,
					 mcp->oauth_idp_endpoint, b.data);
	mcp_oauth_secret_free(&token);
	mcp_oauth_secret_free(&secret);
	return rc;
}

/* Get a token by a grant that needs no browser. 0, or -1. */
static int mcp_oauth_grant_start(struct mcp_oauth_discovery *od)
{
	char *assertion;
	int rc;

	switch (od->mcp->oauth_grant) {
	case MCP_GRANT_CLIENT_CREDENTIALS:
		return mcp_oauth_token_grant(od, NULL);
	case MCP_GRANT_ENTERPRISE:
		return mcp_oauth_exchange_start(od);
	case MCP_GRANT_JWT_BEARER:
		assertion = mcp_oauth_secret(mcp_owner(od->mcp),
					     od->mcp->oauth_assertion_ref);
		if (!assertion)
			return -1;
		rc = mcp_oauth_token_grant(od, assertion);
		mcp_oauth_secret_free(&assertion);
		return rc;
	case MCP_GRANT_CODE:
		break;
	}
	return -1;
}

static int mcp_oauth_discovery_submit(struct mcp_oauth_discovery *od)
{
	struct fyai_mcp *mc;
	int rc;

	mc = mcp_owner(od->mcp);
	od->curl = curl_easy_init();
	/* Reserve SIGALRM for the watchdog. */
	curl_easy_setopt(od->curl, CURLOPT_NOSIGNAL, 1L);

	fyai_diag_check(mc->diag, od->curl, err_out,
			 "could not create OAuth discovery transfer");
	curl_easy_setopt(od->curl, CURLOPT_URL, od->url);
	curl_easy_setopt(od->curl, CURLOPT_WRITEFUNCTION, write_response);
	curl_easy_setopt(od->curl, CURLOPT_WRITEDATA, &od->response);
	curl_easy_setopt(od->curl, CURLOPT_TIMEOUT, (long)od->mcp->timeout);
	curl_easy_setopt(od->curl, CURLOPT_USERAGENT, mc->link->user_agent);
	if (od->state == MCP_OD_TOKEN &&
	    od->mcp->oauth_token_auth_method == MCP_TOKEN_AUTH_BASIC) {
		curl_easy_setopt(od->curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
		curl_easy_setopt(od->curl, CURLOPT_USERNAME,
				 od->mcp->oauth_client_id);
		curl_easy_setopt(od->curl, CURLOPT_PASSWORD,
				 od->mcp->oauth_client_secret);
	}
	if (od->body) {
		curl_easy_setopt(od->curl, CURLOPT_POSTFIELDS, od->body);
		rc = mcp_oauth_send_headers(od);
		fyai_diag_check(mc->diag, !rc, err_out,
				 "could not build the headers of the request");
		curl_easy_setopt(od->curl, CURLOPT_HTTPHEADER,
				 od->send_headers);
	}
	curl_easy_setopt(od->curl, CURLOPT_HEADERFUNCTION,
			 mcp_oauth_as_header);
	curl_easy_setopt(od->curl, CURLOPT_HEADERDATA, od->mcp);
	od->transfer = fyai_curl_submit(mc->link->pump, od->curl,
					mcp_oauth_discovery_complete, od);
	fyai_diag_check(mc->diag, od->transfer, err_out,
			 "could not submit OAuth discovery transfer");
	return 0;

err_out:
	return -1;
}

static int mcp_oauth_discovery_start_for(struct fyai_mcp_ctx *mcp,
					  struct mcp_startup *su)
{
	struct mcp_oauth_discovery *od;
	int rc;

	od = calloc(1, sizeof(*od));
	fyai_diag_check(mcp_owner(mcp)->diag, od, err_out,
			 "could not allocate OAuth discovery");
	od->mcp = mcp;
	od->startup = su;
	od->state = MCP_OD_RESOURCE;
	od->ncand = fyai_mcp_oauth_resource_urls(mcp->endpoint,
			mcp->oauth_resource_metadata, od->cand);
	od->url = od->ncand ? strdup(od->cand[0]) : NULL;
	fyai_diag_check(mcp_owner(mcp)->diag, od->url, err_free,
			 "could not derive the OAuth resource metadata URL");
	mcp->oauth_discovery = od;
	rc = mcp_oauth_discovery_submit(od);
	fyai_diag_check(mcp_owner(mcp)->diag, !rc, err_free,
			 "could not start OAuth discovery");
	return 0;

err_free:
	mcp_oauth_discovery_destroy(od);
err_out:
	return -1;
}

static int mcp_oauth_discovery_start(struct mcp_startup *su)
{
	return mcp_oauth_discovery_start_for(su->mcp, su);
}

/*
 * A protected tools/call may return 401 even though Google allowed the
 * unauthenticated initialize and tools/list requests. Start OAuth recovery
 * directly in that case. Once mcp_oauth_resume() installs the replacement
 * token it advances this parked startup through initialize, initialized, and
 * tools/list; callers waiting on MCP_SRV_CONNECTING then retry their call.
 */
static int mcp_oauth_recovery_begin(struct fyai_mcp_ctx *mcp)
{
	int rc;

	mcp->state = MCP_SRV_CONNECTING;
	mcp->recovering = true;
	rc = mcp_oauth_discovery_start_for(mcp, NULL);
	fyai_diag_check(mcp_owner(mcp)->diag, !rc, err_out,
			 "could not start MCP OAuth recovery");
	return 0;

err_out:
	mcp->recovering = false;
	mcp->state = MCP_SRV_FAILED;
	return -1;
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

static void mcp_startup_collect(struct fyai_mcp_ctx *mcp, fy_generic result)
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

#define MCP_INSTRUCTIONS_MAX 4096

/*
 * Append @n bytes of a text of a server, with "</" written as "<\/" so that
 * it cannot close the frame that holds it. 0, or -1.
 */
static int mcp_append_data_text(struct fyai_buf *b, const char *text, size_t n)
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
static fy_generic mcp_request_params_progress(struct fyai_mcp_ctx *mcp,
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

static fy_generic mcp_request_params(struct fyai_mcp_ctx *mcp,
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
static void mcp_startup_enter(struct mcp_startup *su,
			      enum mcp_startup_phase phase)
{
	su->phase = phase;
	su->attempt = 0;
	su->id = phase == MCP_SU_NOTIFY ? 0 :
		jsonrpc_conn_next_id(su->mcp->conn);
	mcp_startup_step(su);
}

/* Begin a created server's asynchronous startup. */
static void mcp_startup_begin(struct fyai_mcp_ctx *mcp)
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

static int mcp_stdio_spawn(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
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

static void mcp_source_closed(void *data);

/* The connection to the process of a stdio server. */
static struct jsonrpc_conn *mcp_stdio_conn(struct fyai_mcp *mc,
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

static enum fyai_event_action mcp_source_restart(const struct fyai_event *ev);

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

static struct fyai_mcp_ctx *
mcp_find_server(struct fyai_mcp *mc, const char *name)
{
	struct fyai_mcp_ctx *mcp;

	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (!mcp->removed && !strcmp(mcp->name, name))
			return mcp;
	return NULL;
}

/* Find detached source @name still within its grace period, or NULL. */
static struct fyai_mcp_ctx *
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
		fyai_mcp_oauth_refresh_abort(mcp->oauth_refresh);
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
static void mcp_sources_publish(struct fyai_mcp *mc)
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

/*
 * The legacy -32042 retry of a call:
 *   NONE   -- the call asks for pages -->  ASKING
 *   ASKING -- every page was accepted -->  SENT (final)
 */
enum mcp_url_retry {
	MCP_URL_NONE,
	MCP_URL_ASKING,
	MCP_URL_SENT,
};

/*
 * The life of a call. The last three states are final.
 *
 *   from       event                              to
 *   ---------  ---------------------------------  -----------------------
 *   (new)      the server is not ready            WAITING
 *   (new)      the server is ready                PRIMARY
 *   WAITING    the server got ready               PRIMARY
 *   PRIMARY    input_required                     INPUT
 *   INPUT      every input was answered           PRIMARY, TASK_UPDATE
 *   PRIMARY    the answer is a task               TASK
 *   TASK       the poll time came                 TASK_POLL
 *   TASK_POLL  the task still runs                TASK
 *   TASK_POLL  the task needs input               INPUT
 *   PRIMARY    the session is gone                RECOVER_INITIALIZE
 *   RECOVER_*  the step was answered              RECOVER_NOTIFY, PRIMARY
 *   any        cancel                             CANCELLING, CANCELLED
 *   any        an answer, or a failure            COMPLETED, FAILED
 */
enum fyai_mcp_call_state {
	FYAIMCS_WAITING,		/* target server not yet READY; parked */
	FYAIMCS_PRIMARY,
	FYAIMCS_INPUT,			/* input_required: the answers are due */
	FYAIMCS_TASK,			/* a task runs; the next poll is timed */
	FYAIMCS_TASK_POLL,		/* tasks/get is in flight */
	FYAIMCS_TASK_UPDATE,		/* tasks/update is in flight */
	FYAIMCS_RECOVER_INITIALIZE,
	FYAIMCS_RECOVER_NOTIFY,
	FYAIMCS_CANCELLING,		/* cancel recorded; the phase is dropped */
	FYAIMCS_COMPLETED,
	FYAIMCS_CANCELLED,
	FYAIMCS_FAILED,
};

/* Poll interval while a call is parked waiting for its server to settle. */
#define FYAI_MCP_CALL_WAIT_TICK_MS 50

struct fyai_mcp_call_request {
	struct fyai_mcp *owner;
	struct fyai_mcp_ctx *mcp;
	struct jsonrpc_request *req;
	struct fyai_event_source *wait_timer;	/* armed while FYAIMCS_WAITING */
	int wait_remaining_ms;			/* park budget left */
	fyai_mcp_call_complete_fn complete;
	void *userdata;
	char *tool_name;
	const char *method;
	bool raw_result;
	size_t raw_max;			/* most bytes of a raw result, or 0 */
	char *params_text;
	long long id;			/* the tools/call id, reused across retry */
	fy_generic result;
	enum fyai_mcp_call_state state;
	bool result_ok;
	bool auth_retry_done;
	unsigned int stepups;		/* authorizations for more scope */
	char *stepup_scope;		/* the scope of a 403 insufficient_scope */
	char *bind_error;	/* a bound action that cannot be called */
	char *event_id;		/* the event that a bound action answers */
	/* Multi round-trip request: the answers so far, and what is due. */
	struct fy_generic_builder *gb;	/* holds what the rounds keep */
	fy_generic input_responses;	/* key -> result, in @gb */
	char *request_state;		/* echoed byte for byte */
	/*
	 * Legacy error -32042: the pages that the server wants opened, and
	 * how far the one retry that they allow got.
	 */
	fy_generic url_elicits;
	enum mcp_url_retry url_retry;
	int rounds;
	int pending;
	/* A task that the server made of the call (extension tasks). */
	char *task_id;
	struct fyai_event_source *task_timer;
	struct fyai_mcp_call_request *task_next;	/* mcp->task_calls */
	bool task_tracked;
};

/* The component that this request stands on. */
static inline struct fyai_mcp *fyai_mcp_call_request_owner(const struct fyai_mcp_call_request *o)
{
	return o->owner;
}

static bool
fyai_mcp_call_state_final(enum fyai_mcp_call_state state)
{
	return state == FYAIMCS_COMPLETED ||
	       state == FYAIMCS_CANCELLED ||
	       state == FYAIMCS_FAILED;
}

static struct fyai_mcp_ctx *
mcp_find_tool_server(struct fyai_mcp *mc, const char *name,
		     const char **tool_namep)
{
	struct fyai_mcp_ctx *mcp;
	const char *server_name;
	const char *sep;
	size_t server_len;

	server_name = name + sizeof(MCP_PREFIX) - 1;
	sep = strstr(server_name, "__");
	if (!sep)
		return NULL;
	server_len = (size_t)(sep - server_name);
	for (mcp = mc->conns; mcp; mcp = mcp->next)
		if (strlen(mcp->name) == server_len &&
		    !strncmp(mcp->name, server_name, server_len))
			break;
	if (mcp && tool_namep)
		*tool_namep = sep + 2;
	return mcp;
}

/* True when a content item is meant for the user only (audience). */
static bool mcp_item_user_only(fy_generic item)
{
	fy_generic aud = fy_get(fy_get(item, "annotations", fy_map_empty),
				"audience", fy_invalid), a;

	if (!fy_is_sequence(aud) || !fy_len(aud))
		return false;
	fy_foreach(a, aud)
		if (!strcmp(fy_castp(&a, ""), "assistant"))
			return false;
	return true;
}

/* The outputSchema of tool @name of @mcp, or invalid. */
static fy_generic mcp_tool_output_schema(struct fyai_mcp_ctx *mcp,
					 const char *name)
{
	fy_generic tool;

	if (!fy_is_sequence(mcp->tools_raw))
		return fy_invalid;
	fy_foreach(tool, mcp->tools_raw)
		if (!strcmp(fy_get(tool, "name", ""), name))
			return fy_get(tool, "outputSchema", fy_invalid);
	return fy_invalid;
}

/*
 * The text of a content item for the model, or NULL for none. Images, audio
 * and binary resources are not stored yet: the model gets a note of what
 * they are.
 */
static const char *mcp_item_text(struct fy_generic_builder *gb, fy_generic item)
{
	const char *type = fy_get(item, "type", ""), *mime, *uri;
	struct fyai_buf b = { 0 };
	const char *text, *out = NULL;

	if (!strcmp(type, "text"))
		return fy_get(item, "text", "");
	mime = fy_get(item, "mimeType", "");
	if (!strcmp(type, "image") || !strcmp(type, "audio"))
		return fy_gb_intern_string(gb, fy_sprintfa("[%s %s, %lld bytes, not shown]", type, mime,
				   (long long)fyai_base64_decoded_size(fy_get(item, "data", ""))));
	if (!strcmp(type, "resource_link"))
		return fy_gb_intern_string(gb, fy_sprintfa("[resource link: %s name=\"%s\" mime=\"%s\"]",
				   fy_get(item, "uri", ""),
				   fy_get(item, "name", ""),
				   fy_get(item, "mimeType", "")));
	if (!strcmp(type, "resource")) {
		item = fy_get(item, "resource", fy_map_empty);
		uri = fy_get(item, "uri", "");
		if (fy_is_valid(fy_get(item, "text", fy_invalid))) {
			text = fy_get(item, "text", "");
			if (!fyai_buf_appendf(&b, "<resource uri=\"%s\">",
					      uri) &&
			    !mcp_append_data_text(&b, text, strlen(text)) &&
			    !fyai_buf_append(&b, "</resource>"))
				out = fy_gb_intern_string(gb, b.data);
			free(b.data);
			return out;
		}
		return fy_gb_intern_string(gb, fy_sprintfa("[resource %s, %s, %lld bytes, not shown]",
				   uri, fy_get(item, "mimeType", ""),
				   (long long)fyai_base64_decoded_size(fy_get(item, "blob", ""))));
	}
	return NULL;
}

/*
 * An image item as parts for the model: its words and the image, which a
 * grammar carries in the way it has. fy_invalid when the model reads no
 * images, or the item is not a supported image or is too large: the note of
 * mcp_item_text() stands then.
 */
static fy_generic mcp_item_image(struct fyai_mcp *mc, fy_generic item)
{
	struct fy_generic_builder *gb = mc->transient->gb;
	struct fyai_media_image image = { 0 };
	fy_generic part, parts = fy_invalid;
	unsigned char *bytes = NULL;
	char label[32], *text = NULL;
	size_t len = 0;
	const char *data = fy_get(item, "data", "");
	int rc;

	if (strcmp(fy_get(item, "type", ""), "image") ||
	    !mc->cfg->image_input_supported || !*data)
		goto out;
	bytes = fyai_base64_decode(data, &len);
	if (!bytes)
		goto out;
	if (mc->cfg->media_max_bytes > 0 &&
	    len > (size_t)mc->cfg->media_max_bytes)
		goto out;
	rc = fyai_media_image_bytes(NULL, gb, bytes, len,
				    fy_get(item, "mimeType", (const char *)NULL),
				    "mcp", &image);
	if (rc)
		goto out;
	part = fyai_media_image_part(gb, &image);
	if (!fy_is_valid(part))
		goto out;
	fyai_size_label(label, sizeof(label), (long long)image.bytes);
	rc = asprintf(&text, "image: %s %ux%u, %s (%llu bytes)",
		      fyai_media_type_name(image.type), image.width,
		      image.height, label, (unsigned long long)image.bytes);
	if (rc < 0) {
		text = NULL;
		goto out;
	}
	parts = fy_sequence(gb, fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
					   "text", text), part);
out:
	fyai_media_image_release(&image);
	free(text);
	free(bytes);
	return parts;
}

/*
 * The output of a tools/call for the model. @failp is set when the result
 * breaks the outputSchema of its tool: the output is then the problems.
 */
static fy_generic
mcp_tool_output(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
		const char *tool, fy_generic result, bool *failp)
{
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic content, item, output = fy_seq_empty;
	fy_generic structured, schema, report, image, part, old, t;
	const char *text;
	char *problems;
	bool parts = false;

	content = fy_get(result, "content", fy_seq_empty);
	structured = fy_get(result, "structuredContent", fy_invalid);
	schema = mcp_tool_output_schema(mcp, tool);
	if (fy_is_valid(structured) && fy_is_valid(schema)) {
		report = fyai_schema_validate(gb, schema, structured);
		if (!fyai_schema_valid(report)) {
			problems = fyai_schema_report_string(report);
			*failp = true;
			text = fy_sprintfa("tool error: MCP server '%s' sent a "
					   "result that breaks the output schema "
					   "of '%s': %s", mcp->name, tool,
					   problems ? problems : "invalid");
			free(problems);
			return fy_value(gb, text);
		}
	}
	fy_foreach(item, content) {
		if (mcp_item_user_only(item))
			continue;
		image = mcp_item_image(mc, item);
		if (fy_is_valid(image)) {
			/* From the first image on, the output is parts. */
			if (!parts) {
				old = output;
				output = fy_seq_empty;
				fy_foreach(t, old)
					output = fy_append(gb, output,
						fy_mapping(gb, "type",
							   FYAI_MEDIA_PART_TEXT,
							   "text", t));
				parts = true;
			}
			fy_foreach(part, image)
				output = fy_append(gb, output, part);
			continue;
		}
		text = mcp_item_text(gb, item);
		if (text && *text)
			output = fy_append(gb, output, parts ?
				fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
					   "text", text) : fy_value(gb, text));
	}
	if (!fy_len(output) && fy_is_valid(structured)) {
		text = emit_json_string(gb, structured);
		if (text)
			return fy_value(gb, text);
	}
	if (fy_len(output) == 1 && !parts)
		return fy_get(output, 0);
	if (fy_len(output))
		return output;
	return fy_gb_internalize(gb, result);
}

static void mcp_task_untrack(struct fyai_mcp_call_request *request);

static void
fyai_mcp_call_finish(struct fyai_mcp_call_request *request,
		     enum fyai_mcp_call_state state,
		     fy_generic result, bool ok)
{
	request->state = state;
	request->result = result;
	request->result_ok = ok;
	mcp_task_untrack(request);
	if (state == FYAIMCS_COMPLETED && ok && request->event_id)
		mcp_event_answered(request->owner, request->mcp->name,
				   request->event_id);
	if (request->complete)
		request->complete(request, request->userdata);
}

static void mcp_call_url_elicit(struct fyai_mcp_call_request *request);
static void fyai_mcp_call_req_done(struct jsonrpc_request *req, void *userdata);
static int fyai_mcp_call_submit_phase(struct fyai_mcp_call_request *request);

/* All answers are in: send the request again, with a new id. */
static void mcp_call_input_resume(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	fy_generic key, answer;

	if (request->url_retry == MCP_URL_ASKING) {
		/* Every page must be accepted; the call has no answers. */
		fy_foreach_key_value(key, answer, request->input_responses)
			if (strcmp(fy_get(answer, "action", ""), "accept")) {
				fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					fy_value(mc->transient->gb,
						 "tool error: MCP server needs "
						 "a page opened, and it was "
						 "declined"), false);
				return;
			}
		request->input_responses = fy_invalid;
		request->url_retry = MCP_URL_SENT;
	}

	if (request->task_id) {
		/* The answers of a task go by tasks/update, then it is polled. */
		request->state = FYAIMCS_TASK_UPDATE;
	} else {
		request->state = FYAIMCS_PRIMARY;
		request->id = jsonrpc_conn_next_id(request->mcp->conn);
	}
	if (fyai_mcp_call_submit_phase(request))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: MCP call could not be sent again"),
			false);
}

static void mcp_call_input_put(struct fyai_mcp_call_request *request,
			       const char *key, fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fy_generic_builder *gb;

	if (!request->gb)
		request->gb = mcp_object_builder(mc);
	gb = request->gb;
	if (!gb)
		return;
	request->input_responses = fy_assoc(gb, request->input_responses,
		fy_gb_intern_string(gb, key), fy_gb_internalize(gb, result));
}

/* A form of the call was answered by the user. */
static void mcp_call_input_answer(void *data, const char *key, fy_generic result)
{
	struct fyai_mcp_call_request *request = data;

	if (request->state != FYAIMCS_INPUT)
		return;
	mcp_call_input_put(request, key, result);
	if (!--request->pending)
		mcp_call_input_resume(request);
}

/*
 * The server wants input (resultType input_required). Answer each input
 * request: roots at once, a form through the user. When all are in, the
 * call goes again (section 5.2 of doc/mcp-modern-plan.md).
 */
static void mcp_call_input(struct fyai_mcp_call_request *request,
			   fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_mcp_ctx *mcp = request->mcp;
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic inputs = fy_get(result, "inputRequests", fy_invalid);
	fy_generic key, ir, answer;
	const char *k, *method, *rs;

	if (++request->rounds > mc->cfg->mcp_mrtr_rounds || !fy_is_mapping(inputs)) {
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(gb, request->rounds > mc->cfg->mcp_mrtr_rounds ?
				 "tool error: MCP server asked for input too "
				 "many times" :
				 "tool error: MCP server sent input_required "
				 "without inputRequests"), false);
		return;
	}
	rs = fy_get(result, "requestState", (const char *)NULL);
	free(request->request_state);
	request->request_state = rs ? strdup(rs) : NULL;
	request->input_responses = fy_map_empty;
	request->state = FYAIMCS_INPUT;
	request->pending = 1;	/* held until the loop is done */
	fy_foreach_key_value(key, ir, inputs) {
		k = fy_gb_intern_string(gb, fy_castp(&key, ""));
		method = fy_get(ir, "method", "");
		if (!strcmp(method, "roots/list")) {
			answer = fy_mapping(gb, "roots", mcp_roots(mcp, gb));
		} else if (!strcmp(method, "elicitation/create")) {
			request->pending++;
			answer = mcp_elicit_create(mcp, fy_get(ir, "params",
					fy_map_empty), fy_invalid, gb,
					mcp_call_input_answer, request, k);
			if (fy_is_invalid(answer))
				continue;
			request->pending--;
		} else {
			answer = fy_mapping(gb, "error", fy_mapping(gb,
				"code", -32601LL, "message", "not supported"));
		}
		mcp_call_input_put(request, k, answer);
	}
	if (!--request->pending)
		mcp_call_input_resume(request);
}

/*
 * The server answered with -32042 (URLElicitationRequired): its pages go to
 * the user as URL elicitations, and the call is sent again, once, when each
 * was accepted.
 */
static void mcp_call_url_elicit(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fy_generic_builder *gb = mc->transient->gb;
	fy_generic inputs = fy_map_empty, item, asked, input;
	int n = 0;

	fy_foreach(item, request->url_elicits) {
		if (!fy_is_mapping(item))
			continue;
		asked = fy_assoc(gb, item, "mode", "url");
		input = fy_mapping(gb, "method", "elicitation/create",
				   "params", asked);
		inputs = fy_assoc(gb, inputs, fy_sprintfa("u%d", n++), input);
	}
	request->url_elicits = fy_invalid;
	request->url_retry = MCP_URL_ASKING;
	mcp_call_input(request, fy_mapping(gb, "inputRequests", inputs));
}

/* Submit the request for the current call phase. */
static int
fyai_mcp_call_submit_phase(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	const char *method;
	fy_generic params;
	long long id;
	bool notification = false;

	switch (request->state) {
	case FYAIMCS_PRIMARY:
		method = request->method;
		id = request->id;
		params = parse_json_string(mc->transient->gb,
					   request->params_text);
		if (fy_is_valid(params) &&
		    fy_is_mapping(request->input_responses) &&
		    request->url_retry != MCP_URL_ASKING) {
			params = fy_assoc(mc->transient->gb, params,
					  "inputResponses",
					  request->input_responses);
			if (request->request_state)
				params = fy_assoc(mc->transient->gb, params,
						  "requestState",
						  request->request_state);
		}
		/* A server may report progress against the id of a call. */
		if (fy_is_valid(params))
			params = mcp_request_params_progress(request->mcp,
				mc->transient->gb, params,
				!strcmp(method, "tools/call") ? id : -1);
		break;
	case FYAIMCS_RECOVER_INITIALIZE:
		method = "initialize";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = fy_mapping(mc->transient->gb,
			"protocolVersion", request->mcp->protocol_version,
			"capabilities", mcp_client_capabilities(request->mcp,
						mc->transient->gb),
			"clientInfo", fy_mapping("name", "fyai",
						 "version", VERSION));
		break;
	case FYAIMCS_RECOVER_NOTIFY:
		method = "notifications/initialized";
		id = 0;
		notification = true;
		params = fy_map_empty;
		break;
	case FYAIMCS_TASK_POLL:
		method = "tasks/get";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = mcp_request_params(request->mcp, mc->transient->gb,
			fy_mapping(mc->transient->gb, "taskId", request->task_id));
		break;
	case FYAIMCS_TASK_UPDATE:
		method = "tasks/update";
		id = jsonrpc_conn_next_id(request->mcp->conn);
		params = mcp_request_params(request->mcp, mc->transient->gb,
			fy_mapping(mc->transient->gb, "taskId", request->task_id,
				   "inputResponses", request->input_responses));
		break;
	default:
		return -1;
	}
	fyai_diag_check(mc->diag, fy_is_valid(params), err_out,
			 "MCP call parameters are invalid");
	request->req = jsonrpc_request_submit(request->mcp->conn, method,
					      params, id, notification,
					      fyai_mcp_call_req_done, request);
	fyai_diag_check(mc->diag, request->req, err_out,
			 "MCP %s could not submit %s", request->mcp->name,
			 method);
	return 0;

err_out:
	return -1;
}

static void fyai_mcp_call_wait_disarm(struct fyai_mcp_call_request *request)
{
	if (request->wait_timer) {
		fyai_event_source_remove(request->wait_timer);
		request->wait_timer = NULL;
	}
}

/*
 * Poll a parked call's target server. A terminally failed server fails the call
 * fast; a server that becomes READY admits it to the PRIMARY phase; a server
 * still connecting keeps the call parked until it settles or the budget runs
 * out. Runs off the poll timer, so completion never re-enters the submit path.
 */
static enum fyai_event_action
fyai_mcp_call_wait_tick(const struct fyai_event *ev)
{
	struct fyai_mcp_call_request *request = ev->userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	char msg[160];

	if (request->state == FYAIMCS_CANCELLING) {
		fyai_mcp_call_wait_disarm(request);
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(mc->transient->gb, "tool error: interrupted"),
			false);
		return FYAIEA_CONTINUE;
	}
	/* The event loop reports binding errors after submission returns. */
	if (request->bind_error) {
		fyai_mcp_call_wait_disarm(request);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb, request->bind_error),
			false);
		return FYAIEA_CONTINUE;
	}
	switch (request->mcp->state) {
	case MCP_SRV_READY:
		fyai_mcp_call_wait_disarm(request);
		request->state = FYAIMCS_PRIMARY;
		if (fyai_mcp_call_submit_phase(request))
			fyai_mcp_call_finish(request, FYAIMCS_FAILED,
				fy_value(mc->transient->gb,
					 "tool error: MCP call failed"),
				false);
		break;
	case MCP_SRV_FAILED:
		fyai_mcp_call_wait_disarm(request);
		snprintf(msg, sizeof(msg),
			 "tool error: MCP server '%s' is unavailable",
			 request->mcp->name);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
				     fy_value(mc->transient->gb, msg), false);
		break;
	case MCP_SRV_CONNECTING:
		request->wait_remaining_ms -= FYAI_MCP_CALL_WAIT_TICK_MS;
		if (request->wait_remaining_ms <= 0) {
			fyai_mcp_call_wait_disarm(request);
			snprintf(msg, sizeof(msg), "tool error: MCP server '%s' "
				 "did not become ready", request->mcp->name);
			fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					     fy_value(mc->transient->gb, msg),
					     false);
		}
		break;
	}
	return FYAIEA_CONTINUE;
}

/* Start a call when its server is ready. Poll all other server states. */
static int fyai_mcp_call_gate(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_event_loop *el;
	int rc;

	if (request->mcp->state == MCP_SRV_READY && !request->bind_error) {
		request->state = FYAIMCS_PRIMARY;
		return fyai_mcp_call_submit_phase(request);
	}
	el = fyai_loop_get(mc->loop);
	fyai_diag_check(mc->diag, el, err_out,
			 "could not acquire the application event loop");
	request->state = FYAIMCS_WAITING;
	request->wait_remaining_ms = request->mcp->timeout > 0 ?
		request->mcp->timeout * 1000 : 30000;
	rc = fyai_event_add_timer(el, 0, FYAI_MCP_CALL_WAIT_TICK_MS,
				  fyai_mcp_call_wait_tick, request,
				  &request->wait_timer);
	fyai_diag_check(mc->diag, !rc, err_out,
			 "could not park MCP call for '%s'", request->mcp->name);
	return 0;

err_out:
	return -1;
}

/*
 * One request phase completed. Advance the tool-call state machine: deliver the
 * tool output, walk the session-recovery handshake, or fail. HTTP 404 with a
 * live session triggers reinitialize-then-retry; stdio never 404s, so it only
 * ever runs the PRIMARY phase.
 */
/* The call has its result: give it to the model, or fail on isError. */
static void mcp_call_complete(struct fyai_mcp_call_request *request,
			      fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	bool result_error;
	const char *encoded;

	result_error = !request->raw_result && fy_get(result, "isError", false);
	if (!request->raw_result)
		result = mcp_tool_output(mc, request->mcp, request->tool_name,
					 result, &result_error);
	else {
		encoded = emit_json_string(mc->transient->gb, result);
		if (!encoded || strlen(encoded) > (request->raw_max ?
				request->raw_max : 65536)) {
			result_error = true;
			result = fy_value(mc->transient->gb, request->raw_max ?
				"tool error: MCP response is too large" :
				"tool error: MCP resource response exceeds "
				"64 KiB");
		}
	}
	fyai_mcp_call_finish(request, result_error ? FYAIMCS_FAILED :
			     FYAIMCS_COMPLETED, result, !result_error);
}

/* Poll the task again after @ms, between 50 ms and 30 s. */
static enum fyai_event_action mcp_task_tick(const struct fyai_event *ev)
{
	struct fyai_mcp_call_request *request = ev->userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);

	request->task_timer = NULL;
	if (request->state != FYAIMCS_TASK)
		return FYAIEA_CONTINUE;
	request->state = FYAIMCS_TASK_POLL;
	if (fyai_mcp_call_submit_phase(request))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: the task could not be polled"),
			false);
	return FYAIEA_CONTINUE;
}

static void mcp_task_track(struct fyai_mcp_call_request *request);

static void mcp_task_wait(struct fyai_mcp_call_request *request, long long ms)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_event_loop *el = fyai_loop_get(mc->loop);

	if (ms < 50)
		ms = 50;
	if (ms > 30000)
		ms = 30000;
	request->state = FYAIMCS_TASK;
	if (!el || fyai_event_add_timer(el, (int)ms, 0, mcp_task_tick, request,
					&request->task_timer))
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: the task could not be timed"),
			false);
}

/* The listen stream is sent again with the tasks that calls wait on. */
static void mcp_listen_restart(struct fyai_mcp_ctx *mcp)
{
	mcp_listen_release(mcp);
	mcp_subscribe(mcp);
}

static fy_generic mcp_task_ids(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb)
{
	struct fyai_mcp_call_request *r;
	fy_generic ids = fy_seq_empty;

	for (r = mcp->task_calls; r; r = r->task_next)
		if (r->task_id)
			ids = fy_append(gb, ids, fy_value(gb, r->task_id));
	return ids;
}

static void mcp_task_track(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp_ctx *mcp = request->mcp;

	if (request->task_tracked || mcp->era != MCP_ERA_MODERN)
		return;
	request->task_tracked = true;
	request->task_next = mcp->task_calls;
	mcp->task_calls = request;
	mcp_listen_restart(mcp);
}

static void mcp_task_untrack(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp_ctx *mcp = request->mcp;
	struct fyai_mcp_call_request **link;

	if (!request->task_tracked)
		return;
	for (link = &mcp->task_calls; *link; link = &(*link)->task_next)
		if (*link == request) {
			*link = request->task_next;
			break;
		}
	request->task_tracked = false;
	request->task_next = NULL;
	mcp_listen_restart(mcp);
}

/* A task of the server changed: poll it now, not at the next interval. */
static void mcp_task_notified(struct fyai_mcp_ctx *mcp, const char *task_id)
{
	struct fyai_mcp_call_request *r;

	for (r = mcp->task_calls; r; r = r->task_next) {
		if (!r->task_id || strcmp(r->task_id, task_id) ||
		    r->state != FYAIMCS_TASK)
			continue;
		if (r->task_timer) {
			fyai_event_source_remove(r->task_timer);
			r->task_timer = NULL;
		}
		r->state = FYAIMCS_TASK_POLL;
		if (fyai_mcp_call_submit_phase(r))
			fyai_mcp_call_finish(r, FYAIMCS_FAILED,
				fy_value(mcp_owner(mcp)->transient->gb,
					 "tool error: the task could not be "
					 "polled"), false);
		return;
	}
}

/* The server made a task of the call: remember it and poll. */
static void mcp_task_begin(struct fyai_mcp_call_request *request,
			   fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct fyai_mcp_ctx *mcp = request->mcp;
	const char *id = fy_get(result, "taskId", "");

	/* No tasks/ request goes to a server without the extension. */
	if (!*id || !mcp->tasks_enabled || mcp->era != MCP_ERA_MODERN ||
	    !mcp->tasks_offered) {
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb,
				 "tool error: MCP server made a task that "
				 "fyai did not ask for"), false);
		return;
	}
	free(request->task_id);
	request->task_id = strdup(id);
	mcp_task_track(request);
	mcp_task_wait(request, fy_get(result, "pollIntervalMs", 1000LL));
}

/* The answer to tasks/get: act on the status of the task. */
static void mcp_task_status(struct fyai_mcp_call_request *request,
			    fy_generic result)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	const char *status = fy_get(result, "status", "");
	fy_generic err;

	if (!strcmp(status, "completed")) {
		mcp_call_complete(request, fy_get(result, "result", fy_map_empty));
	} else if (!strcmp(status, "input_required")) {
		mcp_call_input(request, result);
	} else if (!strcmp(status, "failed") || !strcmp(status, "cancelled")) {
		err = fy_get(result, "error", fy_invalid);
		fyai_mcp_call_finish(request, FYAIMCS_FAILED,
			fy_value(mc->transient->gb, fy_sprintfa(
				"tool error: the task %s: %s", status,
				fy_get(err, "message",
				       fy_get(result, "statusMessage", "")))),
			false);
	} else {
		mcp_task_wait(request, fy_get(result, "pollIntervalMs", 1000LL));
	}
}

static void mcp_task_cancel_done(struct jsonrpc_request *req, void *userdata)
{
	(void)userdata;
	jsonrpc_request_destroy(req);
}

/* Tell the server that the call is cancelled: cooperative. */
static void mcp_task_cancel(struct fyai_mcp_call_request *request)
{
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	struct jsonrpc_request *r;
	fy_generic params;

	if (!request->task_id || !request->mcp->conn)
		return;
	params = mcp_request_params(request->mcp, mc->transient->gb,
		fy_mapping(mc->transient->gb, "taskId", request->task_id));
	r = jsonrpc_request_submit(request->mcp->conn, "tasks/cancel", params,
		jsonrpc_conn_next_id(request->mcp->conn), false,
		mcp_task_cancel_done, NULL);
	if (r)
		jsonrpc_request_quiet(r);
}

static void fyai_mcp_call_req_done(struct jsonrpc_request *req, void *userdata)
{
	struct fyai_mcp_call_request *request = userdata;
	struct fyai_mcp *mc = fyai_mcp_call_request_owner(request);
	fy_generic result = jsonrpc_request_result(req);
	bool ok = jsonrpc_request_ok(req);
	long status = jsonrpc_request_http_status(req);
	CURLcode code = jsonrpc_request_curl_code(req);
	const char *protocol;
	const char *challenge;
	const char *response_body;
	const char *tool_error;
	const char *kind;

	challenge = jsonrpc_request_response_header(req, "WWW-Authenticate");
	response_body = jsonrpc_request_response_body(req);
	free(request->stepup_scope);
	request->stepup_scope = NULL;
	if (status == 403 && challenge) {
		char *err = mcp_auth_param(challenge, "error");

		if (err && !strcmp(err, "insufficient_scope"))
			request->stepup_scope = mcp_auth_param(challenge, "scope");
		free(err);
	}
	request->url_elicits = fy_invalid;
	if (!ok && request->state == FYAIMCS_PRIMARY && request->url_retry == MCP_URL_NONE &&
	    jsonrpc_request_error_code(req) == MCP_ERR_URL_ELICITATION) {
		if (!request->gb)
			request->gb = mcp_object_builder(mc);
		if (request->gb)
			request->url_elicits = fy_gb_internalize(request->gb,
				fy_get(jsonrpc_request_error_data(req),
				       "elicitations", fy_invalid));
	}
	if (status == 401 && challenge) {
		free(request->mcp->oauth_resource_metadata);
		request->mcp->oauth_resource_metadata = mcp_auth_param(
			challenge, "resource_metadata");
		mcp_oauth_hint_set(request->mcp,
				   mcp_auth_param(challenge, "scope"));
	}
	if (!ok) {
		if (response_body && *response_body)
			mcp_set_error(request->mcp,
				      "%s failed (HTTP %ld): %.512s",
				      request->method, status, response_body);
		else if (status || code != CURLE_OK)
			mcp_set_error(request->mcp,
				      "%s failed: %s (HTTP %ld)",
				      request->method, curl_easy_strerror(code),
				      status);
		else
			mcp_set_error(request->mcp,
				      "%s failed: %s transport error",
				      request->method,
				      mcp_transport_name(request->mcp->transport));
	}
	/* The answer goes with the request: copy what is read after it. */
	result = fy_gb_internalize(mc->transient->gb, result);
	jsonrpc_request_destroy(req);
	request->req = NULL;

	if (request->state == FYAIMCS_CANCELLING) {
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(mc->transient->gb, "tool error: interrupted"),
			false);
		return;
	}
	if (!ok && fy_is_sequence(request->url_elicits) &&
	    fy_len(request->url_elicits)) {
		mcp_call_url_elicit(request);
		return;
	}
	if (ok) {
		switch (request->state) {
		case FYAIMCS_PRIMARY:
			kind = fy_get(result, "resultType", "complete");
			if (!strcmp(kind, "input_required")) {
				mcp_call_input(request, result);
				return;
			}
			if (!strcmp(kind, "task")) {
				mcp_task_begin(request, result);
				return;
			}
			if (strcmp(kind, "complete")) {
				fyai_mcp_call_finish(request, FYAIMCS_FAILED,
					fy_value(mc->transient->gb,
						 fy_sprintfa("tool error: MCP server "
							     "answered with the result "
							     "type '%s', which fyai does "
							     "not handle", kind)),
					false);
				return;
			}
			mcp_call_complete(request, result);
			return;
		case FYAIMCS_TASK_POLL:
			mcp_task_status(request, result);
			return;
		case FYAIMCS_TASK_UPDATE:
			mcp_task_wait(request, 0);
			return;
		case FYAIMCS_RECOVER_INITIALIZE:
			protocol = fy_get(result, "protocolVersion", "");
			if (!fy_str_empty(protocol) && !mcp_legacy_version_supported(protocol)) {
				fyai_error(fyai_mcp_state_ctx(mc),
					   "MCP server '%s' answered with the "
					   "unsupported protocol version '%s'",
					   request->mcp->name, protocol);
				goto failed;
			}
			if (!fy_str_empty(protocol)) {
				protocol = fy_gb_intern_string(mc->cfg->gb,
							       protocol);
				if (!protocol)
					goto failed;
				request->mcp->protocol_version = protocol;
			}
			request->state = FYAIMCS_RECOVER_NOTIFY;
			if (!fyai_mcp_call_submit_phase(request))
				return;
			goto failed;
		case FYAIMCS_RECOVER_NOTIFY:
			request->state = FYAIMCS_PRIMARY;
			if (!fyai_mcp_call_submit_phase(request))
				return;
			goto failed;
		default:
			goto failed;
		}
	}
	if (request->state == FYAIMCS_PRIMARY && status == 401 &&
	    request->mcp->auth_mode == MCP_AUTH_OAUTH &&
	    !request->auth_retry_done) {
		request->auth_retry_done = true;
		fyai_diag_reset(mc->diag);
		request->mcp->oauth_force_refresh = true;
		if (request->mcp->oauth_refresh_timer) {
			fyai_event_source_remove(
				request->mcp->oauth_refresh_timer);
			request->mcp->oauth_refresh_timer = NULL;
		}
		mcp_oauth_refresh_release(request->mcp);
		if (!request->mcp->startup) {
			code = mcp_oauth_recovery_begin(request->mcp);
			if (code)
				goto failed;
		}
		if (!fyai_mcp_call_gate(request))
			return;
	}
	if (request->state == FYAIMCS_PRIMARY && status == 403 &&
	    request->mcp->auth_mode == MCP_AUTH_OAUTH && request->stepup_scope &&
	    request->stepups < MCP_OAUTH_STEPUPS_MAX) {
		if (request->mcp->oauth_allow_browser && !request->mcp->startup) {
			/* Ask for the scopes that we had and the ones it names. */
			mcp_oauth_hint_union(request->mcp, request->stepup_scope);
			request->stepups++;
			fyai_diag_reset(mc->diag);
			request->mcp->oauth_force_login = true;
			mcp_oauth_refresh_release(request->mcp);
			code = mcp_oauth_recovery_begin(request->mcp);
			if (code)
				goto failed;
			if (!fyai_mcp_call_gate(request))
				return;
		} else {
			mcp_set_error(request->mcp, "%s needs scope %s: run "
				      "/mcp login %s", request->mcp->name,
				      request->stepup_scope, request->mcp->name);
			goto failed;
		}
	}
	if (request->state == FYAIMCS_PRIMARY && status == 404 &&
	    request->mcp->session_id) {
		request->mcp->session_id = NULL;
		request->state = FYAIMCS_RECOVER_INITIALIZE;
		if (!fyai_mcp_call_submit_phase(request))
			return;
	}
	if (request->mcp->transport == MCP_TRANSPORT_HTTP)
		fyai_diag_type(mc->diag, FYAIET_ERROR, "MCP %s failed: %s",
			   request->mcp->name,
			   request->mcp->last_error ?
			   request->mcp->last_error : "unknown error");
failed:
	tool_error = request->mcp->last_error ?
		fy_sprintfa("tool error: %s", request->mcp->last_error) :
		"tool error: MCP call failed";
	fyai_mcp_call_finish(request, FYAIMCS_FAILED,
		fy_value(mc->transient->gb, tool_error),
		false);
}

struct fyai_mcp_call_request *
fyai_mcp_call_submit(struct fyai_mcp *mc, const char *name,
		     fy_generic args, fyai_mcp_call_complete_fn complete,
		     void *userdata)
{
	struct fyai_mcp_call_request *request;
	struct fyai_mcp_ctx *mcp;
	fy_generic params, bound;
	const char *params_text;
	const char *tool_name;
	const char *event_id = NULL;
	char *bind_error = NULL;
	int rc;

	tool_name = NULL;
	mcp = mcp_find_tool_server(mc, name, &tool_name);
	if (!mcp)
		return NULL;
	if (fyai_mcp_deferred(mc) && !fyai_mcp_tool_active(mc, name))
		return NULL;
	if (mcp_action_bound(mcp, tool_name)) {
		bound = mcp_action_args(mcp, mc->transient->gb, tool_name,
					args, &event_id, &bind_error);
		if (fy_is_valid(bound))
			args = bound;
	}
	params = fy_mapping(mc->transient->gb,
			    "name", tool_name, "arguments", args);
	params_text = emit_json_string(mc->transient->gb, params);
	fyai_diag_check(mc->diag, params_text, err_out,
			 "could not encode MCP call parameters");
	request = calloc(1, sizeof(*request));
	fyai_diag_check(mc->diag, request, err_out, "out of memory");
	request->owner = mc;
	request->mcp = mcp;
	request->complete = complete;
	request->userdata = userdata;
	request->tool_name = strdup(tool_name);
	request->method = "tools/call";
	request->params_text = strdup(params_text);
	request->id = jsonrpc_conn_next_id(mcp->conn);
	request->result = fy_invalid;
	request->input_responses = fy_invalid;
	request->url_elicits = fy_invalid;
	request->state = FYAIMCS_PRIMARY;
	request->event_id = event_id ? strdup(event_id) : NULL;
	request->bind_error = bind_error;
	bind_error = NULL;
	fyai_diag_check(mc->diag, request->tool_name && request->params_text &&
			 (!event_id || request->event_id),
			 err_free, "out of memory");
	if (mc->cfg->mcp_logging)
		(void)fyai_log_generic(fyai_mcp_state_ctx(mc), "mcp", fy_mapping(
			"event", "tool_call", "server", mcp->name,
			"tool", tool_name));
	rc = fyai_mcp_call_gate(request);
	fyai_diag_check(mc->diag, !rc, err_free,
			 "could not submit MCP call");
	return request;

err_free:
	fyai_mcp_call_destroy(request);
err_out:
	free(bind_error);
	return NULL;
}

void fyai_mcp_call_cancel(struct fyai_mcp_call_request *request)
{
	if (!request || fyai_mcp_call_state_final(request->state))
		return;
	if (request->state == FYAIMCS_INPUT) {
		/* Nothing is in flight: take the forms back and end. */
		mcp_elicit_close_for(request->mcp, request);
		mcp_task_cancel(request);
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(request->owner->transient->gb,
				 "tool error: interrupted"), false);
		return;
	}
	mcp_task_cancel(request);
	if (request->state == FYAIMCS_TASK) {
		/* No request is in flight: end the call now. */
		if (request->task_timer) {
			fyai_event_source_remove(request->task_timer);
			request->task_timer = NULL;
		}
		fyai_mcp_call_finish(request, FYAIMCS_CANCELLED,
			fy_value(request->owner->transient->gb,
				 "tool error: interrupted"), false);
		return;
	}
	request->state = FYAIMCS_CANCELLING;
	if (request->req)
		jsonrpc_request_cancel(request->req);
}

bool fyai_mcp_call_done(const struct fyai_mcp_call_request *request)
{
	return request && fyai_mcp_call_state_final(request->state);
}

fy_generic fyai_mcp_call_collect(struct fyai_mcp_call_request *request,
				 bool *okp)
{
	if (!fyai_mcp_call_done(request) || !okp)
		return fy_invalid;
	*okp = request->result_ok;
	return request->result;
}

void fyai_mcp_call_destroy(struct fyai_mcp_call_request *request)
{
	if (!request)
		return;
	fyai_mcp_call_wait_disarm(request);
	if (request->state == FYAIMCS_INPUT)
		mcp_elicit_close_for(request->mcp, request);
	if (request->task_timer)
		fyai_event_source_remove(request->task_timer);
	free(request->task_id);
	jsonrpc_request_destroy(request->req);
	free(request->request_state);
	free(request->tool_name);
	free(request->params_text);
	free(request->bind_error);
	free(request->stepup_scope);
	free(request->event_id);
	if (request->gb)
		fy_generic_builder_destroy(request->gb);
	free(request);
}

/* A request whose result the caller reads as it is. @method is static. */
static struct fyai_mcp_call_request *
mcp_raw_submit(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
	       const char *method, fy_generic params, size_t max,
	       fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_call_request *request;
	const char *json;

	json = emit_json_string(mc->transient->gb, params);
	if (!json)
		return NULL;
	request = calloc(1, sizeof(*request));
	if (!request)
		return NULL;
	request->owner = mc;
	request->mcp = mcp;
	request->method = method;
	request->raw_result = true;
	request->raw_max = max;
	request->params_text = strdup(json);
	request->id = jsonrpc_conn_next_id(mcp->conn);
	request->result = fy_invalid;
	request->input_responses = fy_invalid;
	request->url_elicits = fy_invalid;
	request->complete = complete;
	request->userdata = userdata;
	if (!request->params_text || fyai_mcp_call_gate(request)) {
		fyai_mcp_call_destroy(request);
		return NULL;
	}
	return request;
}

struct fyai_mcp_call_request *
fyai_mcp_request_submit(struct fyai_mcp *mc, const char *server,
			const char *method, fy_generic params, size_t max,
			fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_ctx *mcp;

	mcp = mcp_find_server(mc, server);
	if (!mcp || mcp->state == MCP_SRV_FAILED || !mcp->skills_supported)
		return NULL;
	return mcp_raw_submit(mc, mcp, method, params, max, complete, userdata);
}

fy_generic fyai_mcp_skill_servers(struct fyai_mcp *mc,
				  struct fy_generic_builder *gb)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic out = fy_seq_empty;

	for (mcp = mc->conns; mcp; mcp = mcp->next) {
		if (mcp->removed || mcp->state != MCP_SRV_READY ||
		    !mcp->skills_supported || fy_empty(mcp->skills))
			continue;
		out = fy_append(gb, out, fy_mapping(gb,
			"server", mcp->name,
			"config", fy_is_mapping(mcp->skills_config) ?
				mcp->skills_config : fy_map_empty,
			"directory_read", (bool)mcp->skills_dir_read,
			"entries", mcp->skills));
	}
	return out;
}

struct fyai_mcp_call_request *
fyai_mcp_resource_submit(struct fyai_mcp *mc, fy_generic args,
			 fyai_mcp_call_complete_fn complete, void *userdata)
{
	struct fyai_mcp_ctx *mcp;
	fy_generic params;
	const char *server = fy_get(args, "server", "");
	const char *operation = fy_get(args, "operation", "");
	const char *uri = fy_get(args, "uri", "");
	const char *cursor = fy_get(args, "cursor", "");
	const char *method;

	mcp = mcp_find_server(mc, server);
	if (!mcp || mcp->state == MCP_SRV_FAILED ||
	    !mcp->resources_supported)
		return NULL;
	if (!strcmp(operation, "list"))
		method = "resources/list";
	else if (!strcmp(operation, "templates"))
		method = "resources/templates/list";
	else if (!strcmp(operation, "read") && *uri)
		method = "resources/read";
	else
		return NULL;
	params = !strcmp(operation, "read") ?
		fy_mapping(mc->transient->gb, "uri", uri) :
		*cursor ? fy_mapping(mc->transient->gb, "cursor", cursor) :
		fy_map_empty;
	return mcp_raw_submit(mc, mcp, method, params, 0, complete, userdata);
}

/*
 * A resource request is submitted by the tool group, which runs it beside the
 * other calls. The registry entry only names the tool.
 */
static fy_generic mcp_resource_tool(struct fyai_ctx *ctx, fy_generic args,
				    bool *okp)
{
	(void)args;
	*okp = false;
	return fy_value(ctx->transient->gb,
			"tool error: mcp_resource runs in a tool group");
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
static void mcp_teardown_begin(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp)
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

/*
 * source_start: the model starts an event source, an MCP server with the
 * Events extension on standard input and output. Its command runs
 * through /bin/sh under the tool sandbox, in @workdir, and lives for the
 * session; cancel stops it.
 */
static fy_generic mcp_source_start_tool(struct fyai_ctx *ctx, fy_generic args,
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
