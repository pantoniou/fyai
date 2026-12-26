/*
 * fyai_mcp_priv.h - what the parts of the MCP client share
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_PRIV_H
#define FYAI_MCP_PRIV_H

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
#include "fyai_mcp_host_ops.h"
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

struct mcp_startup;
struct mcp_oauth_discovery;
struct mcp_decision;

struct mcp_elicit;
struct mcp_ev_stream;

struct fyai_mcp_oauth_refresh;

enum mcp_transport {
	MCP_TRANSPORT_HTTP,
	MCP_TRANSPORT_STDIO,
	MCP_TRANSPORT_TUNNEL,
};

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

/* How the request of a stream may end, and whether its failure was told. */
enum mcp_ev_end {
	MCP_EVEND_OPEN,		/* the request runs, or ended by the server */
	MCP_EVEND_CANCELLED,	/* fyai cancelled it: its end is no failure */
};

enum mcp_ev_report {
	MCP_EVREP_NONE,
	MCP_EVREP_TOLD,		/* the refusal was shown; not again */
};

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

/* fyai_mcp.c */
const char *mcp_transport_name(enum mcp_transport transport);
const char *mcp_keep(struct fyai_mcp *mc, const char *s);
void mcp_set_error(struct fyai_mcp_ctx *mcp, const char *fmt, ...);
bool mcp_server_name_valid(const char *name);
void mcp_ctx_init_generics(struct fyai_mcp_ctx *mcp);
struct fyai_mcp_ctx *
mcp_find_server(struct fyai_mcp *mc, const char *name);
struct fyai_mcp_ctx *
mcp_find_detached(struct fyai_mcp *mc, const char *name);
void mcp_sources_publish(struct fyai_mcp *mc);
void mcp_teardown_begin(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp);

/* fyai_mcp_conn.c */
const char *mcp_http_user_agent(void *userdata);
int mcp_auth_headers(struct fyai_mcp_ctx *mcp, const char *http_method,
			    struct curl_slist **headers);
bool mcp_http_retry(void *userdata, long status, const char *challenge,
			   const char *http_method, struct curl_slist **headers);
int mcp_http_add_headers(void *userdata,
				const char *method, fy_generic params,
				struct curl_slist **headers);
void mcp_http_response_header(void *userdata, const char *line,
				     size_t len);
enum mcp_startup_phase mcp_startup_first(struct fyai_mcp_ctx *mcp);
void mcp_startup_settle(struct mcp_startup *su,
			       enum mcp_server_state state);
fy_generic mcp_client_capabilities(struct fyai_mcp_ctx *mcp,
					  struct fy_generic_builder *gb);
void mcp_startup_collect(struct fyai_mcp_ctx *mcp, fy_generic result);
int mcp_append_data_text(struct fyai_buf *b, const char *text, size_t n);
fy_generic mcp_request_params_progress(struct fyai_mcp_ctx *mcp,
					      struct fy_generic_builder *gb,
					      fy_generic params,
					      long long progress);
fy_generic mcp_request_params(struct fyai_mcp_ctx *mcp,
				     struct fy_generic_builder *gb,
				     fy_generic params);
void mcp_startup_enter(struct mcp_startup *su,
			      enum mcp_startup_phase phase);
void mcp_startup_begin(struct fyai_mcp_ctx *mcp);
int mcp_stdio_spawn(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
			   fy_generic config);
struct jsonrpc_conn *mcp_stdio_conn(struct fyai_mcp *mc,
					   struct fyai_mcp_ctx *mcp);

/* fyai_mcp_catalog.c */
void mcp_tools_relist(struct fyai_mcp_ctx *mcp);

/* fyai_mcp_authz.c */
void mcp_oauth_secret_free(char **secretp);
void mcp_oauth_keys_free(struct fyai_mcp_ctx *mcp);
void mcp_oauth_refresh_release(struct fyai_mcp_ctx *mcp);
char *mcp_auth_param(const char *challenge, const char *name);
const char *mcp_server_auth_token(struct fyai_mcp *mc,
					 fy_generic config);
int mcp_server_auth_mode(struct fyai_mcp *mc, fy_generic config,
				enum mcp_auth_mode *modep);
int mcp_oauth_configure_client(struct fyai_mcp *mc,
				      struct fyai_mcp_ctx *mcp,
				      fy_generic auth);
void mcp_oauth_discovery_destroy(struct mcp_oauth_discovery *od);
void mcp_oauth_hint_union(struct fyai_mcp_ctx *mcp, const char *more);
void mcp_oauth_hint_set(struct fyai_mcp_ctx *mcp, char *scope);
char *mcp_oauth_resource_url(const char *endpoint);
int mcp_oauth_bearer_set(struct fyai_mcp_ctx *mcp, const char *token);
int mcp_oauth_discovery_start(struct mcp_startup *su);
int mcp_oauth_recovery_begin(struct fyai_mcp_ctx *mcp);

/* fyai_mcp_events.c */
void mcp_events_subscribe(struct fyai_mcp_ctx *mcp);
void mcp_ev_streams_release(struct fyai_mcp_ctx *mcp);
void mcp_listen_release(struct fyai_mcp_ctx *mcp);
void mcp_subscribe(struct fyai_mcp_ctx *mcp);
void mcp_channel_configure(struct fyai_mcp_ctx *mcp, fy_generic config);
void mcp_channel_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result);
void mcp_channel_message(struct fyai_mcp_ctx *mcp, fy_generic params);
void mcp_events_negotiated(struct fyai_mcp_ctx *mcp);
fy_generic mcp_events_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic kinds, fy_generic result);
void mcp_events_relist(struct fyai_mcp_ctx *mcp);
void mcp_events_release_keep(struct fyai_mcp_ctx *mcp, bool keep);
void mcp_events_release(struct fyai_mcp_ctx *mcp);
bool mcp_action_bound(struct fyai_mcp_ctx *mcp, const char *tool);
void mcp_actions_apply(struct fyai_mcp_ctx *mcp);
fy_generic mcp_action_args(struct fyai_mcp_ctx *mcp,
				  struct fy_generic_builder *gb,
				  const char *tool, fy_generic args,
				  const char **idp, char **whyp);
void mcp_event_answered(struct fyai_mcp *mc, const char *server,
			       const char *id);
void mcp_decisions_release(struct fyai_mcp_ctx *mcp);
extern const struct fyai_evcore_ops mcp_ev_ops;

/* fyai_mcp_host.c */
fy_generic mcp_roots(struct fyai_mcp_ctx *mcp,
			    struct fy_generic_builder *gb);
struct fy_generic_builder *mcp_object_builder(struct fyai_mcp *mc);
void mcp_elicit_release(struct fyai_mcp_ctx *mcp);
void mcp_elicit_close_for(struct fyai_mcp_ctx *mcp, void *cbdata);
fy_generic mcp_elicit_create(struct fyai_mcp_ctx *mcp, fy_generic params,
				    fy_generic id, struct fy_generic_builder *gb,
				    void (*cb)(void *, const char *, fy_generic),
				    void *cbdata, const char *key);
fy_generic mcp_serve(struct jsonrpc_conn *conn, const char *method,
			    fy_generic params, fy_generic id, void *userdata,
			    fy_generic *errorp);

/* fyai_mcp_call.c */
fy_generic mcp_task_ids(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb);
void mcp_task_notified(struct fyai_mcp_ctx *mcp, const char *task_id);

/* fyai_mcp_source.c */
fy_generic mcp_source_start_tool(struct fyai_ctx *ctx, fy_generic args,
					bool *okp);

/* The component that a connection stands on; many connections stand on one. */
static inline struct fyai_mcp *mcp_owner(const struct fyai_mcp_ctx *mcp)
{
	return mcp->owner;
}

#endif
