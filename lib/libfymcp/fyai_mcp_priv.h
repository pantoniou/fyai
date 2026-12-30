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

#include "libfydiag.h"
#include "fymcp_diag.h"
#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_base64.h"
#include "fyai_httputil.h"
#include "fyai_mem.h"
#include "fyai_proc.h"
#include "fyai_buf.h"
#include "fyai_json.h"
#include "fyai_loop.h"
#include "fyai_random.h"
#include "fyai_transient.h"
#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_jsonrpc.h"
#include "fyai_mcp_oauth_spec.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_mcp_state.h"
#include "fyai_oauth.h"
#include "fyai_schema.h"
#include "fyai_mcp.h"

#include "fyai_mcp_proto.h"
#include "fyai_mcp_oauth_urls.h"
#include "fyai_mcp_channel.h"
#include "fyai_mcp_elicit.h"
#include "fyai_mcp_grant.h"
#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_ask_types.h"
#include "fyai_oauth.h"

#define FYMCP_PREFIX "mcp__"

struct fymcp_startup;
struct fymcp_oauth_discovery;

struct fymcp_elicit;
struct fymcp_ev_stream;

struct fyai_mcp_oauth_refresh;

enum fymcp_transport {
	FYMCP_TRANSPORT_HTTP,
	FYMCP_TRANSPORT_STDIO,
	FYMCP_TRANSPORT_TUNNEL,
};

enum fymcp_auth_mode {
	FYMCP_AUTH_BEARER,
	FYMCP_AUTH_OAUTH,
};

enum fymcp_token_auth_method {
	FYMCP_TOKEN_AUTH_NONE,
	FYMCP_TOKEN_AUTH_POST,
	FYMCP_TOKEN_AUTH_BASIC,
	FYMCP_TOKEN_AUTH_AUTO,	/* configured client: the metadata decides */
	FYMCP_TOKEN_AUTH_KEY,	/* private_key_jwt */
};

/* How a token is obtained. Only the first one uses a browser. */
enum fymcp_oauth_grant {
	FYMCP_GRANT_CODE,			/* authorization_code with PKCE */
	FYMCP_GRANT_CLIENT_CREDENTIALS,
	FYMCP_GRANT_JWT_BEARER,		/* the identity of a workload */
	FYMCP_GRANT_ENTERPRISE,		/* token exchange, then JWT bearer */
};

/*
 * Whether tokens are bound to a key of the client (RFC 9449). DISABLED is
 * final; ALLOWED becomes ACTIVE when the authorization server offers it.
 */
enum fymcp_dpop_state {
	FYMCP_DPOP_DISABLED,	/* by the configuration */
	FYMCP_DPOP_ALLOWED,	/* when the authorization server offers it */
	FYMCP_DPOP_ACTIVE,	/* offered: token requests carry a proof */
};

enum fymcp_token_type {
	FYMCP_TOKEN_BEARER,
	FYMCP_TOKEN_DPOP,
};

enum fymcp_server_state {
	FYMCP_SRV_CONNECTING,	/* startup handshake in flight */
	FYMCP_SRV_READY,		/* initialized and tools discovered */
	FYMCP_SRV_FAILED,		/* terminal failure; dropped from the catalogue */
};

/*
 * The window of in-flight events at fyai (see mcp_ev_window_full()):
 *   OPEN   -- the window is full    -->  PAUSED
 *   PAUSED -- half of it is free    -->  OPEN
 */
enum fymcp_ev_window {
	FYMCP_EVWIN_OPEN,
	FYMCP_EVWIN_PAUSED,
};

struct fyai_mcp_ctx {
	struct fyai_mcp_ctx *next;
	struct fyai_mcp *owner;
	struct fyrpc_conn *conn;
	struct fymcp_startup *startup;
	struct fymcp_oauth_discovery *oauth_discovery;
	/* The token refresh: its request, and the startup that waits for it. */
	struct fyai_mcp_oauth_refresh *oauth_refresh;
	struct fymcp_startup *oauth_refresh_su;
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
	struct fymcp_channel *channel;		/* NULL: none */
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
	bool held;		/* the host holds the scope for it */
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
	/* The kinds, credits, trust and routes: the host keeps them. */
	struct fyai_mcp_feed *feed;
	struct fyrpc_request *event_relist;
	bool events_dirty;		/* changed again during the relist */
	/* The tool list again, after notifications/tools/list_changed. */
	struct fyrpc_request *tools_relist;
	fy_generic tools_new, tools_raw_new;	/* gathered until whole */
	bool tools_dirty;		/* changed again during the relist */
	bool tools_list_changed;	/* the server declared tools.listChanged */
	struct fyrpc_request *listen_req;	/* modern subscriptions/listen */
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
	enum fymcp_server_state state;
	enum fymcp_transport transport;
	enum fymcp_auth_mode auth_mode;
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
	enum fymcp_proto_mode proto_mode;
	enum fymcp_era era;
	const char *legacy_version;	/* what initialize asks for */
	bool reprobed;			/* the probe already took a version from -32022 */
	const char *instructions;	/* the server text for the model, or NULL */
	fy_generic roots;		/* the roots of the configuration, or invalid */
	struct fymcp_elicit *elicits;	/* forms that wait for the user */
	bool tasks_enabled;		/* declare the tasks extension */
	bool tasks_offered;		/* the modern server declared it too */
	bool outcomes_wanted;		/* event_outcomes: offer the delivery extension */
	bool delivery;			/* the server takes the delivery extension's outcomes */
	struct fymcp_ev_stream *ev_streams;
	enum fymcp_ev_window ev_window;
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
	enum fymcp_oauth_grant oauth_grant;
	EVP_PKEY *oauth_client_key;		/* of private_key_jwt */
	fy_generic oauth_assertion_ref;		/* of the JWT bearer grant */
	/* The identity provider of an enterprise, for the token exchange. */
	const char *oauth_idp_endpoint;
	const char *oauth_idp_client_id;
	fy_generic oauth_idp_secret_ref;
	fy_generic oauth_idp_token_ref;
	enum fymcp_dpop_state dpop;
	enum fymcp_token_type oauth_token_type;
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
	enum fymcp_token_auth_method oauth_token_auth_method;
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

enum fymcp_startup_phase {
	FYMCP_SU_PROBE,		/* server/discover, to find the era */
	FYMCP_SU_INIT,
	FYMCP_SU_NOTIFY,
	FYMCP_SU_DISCOVER,
	FYMCP_SU_EVENTS,		/* events/list, when the server has events */
	FYMCP_SU_SKILLS,		/* skills/list, when the server has skills */
};

/* One server's asynchronous startup handshake: initialize, initialized,
 * paginated tools/list, then paginated events/list for an event source.
 * It settles the server READY or FAILED and drives the next step from each
 * request completion. */
struct fymcp_startup {
	struct fyai_mcp_ctx *mcp;
	struct fyrpc_request *req;
	struct fyai_event_source *timer;
	char *cursor;
	long long id;			/* current request id, reused across retry */
	enum fymcp_startup_phase phase;
	int attempt;
	bool probe_timed_out;		/* the probe waited the whole probe_timeout */
};

/* How the request of a stream may end, and whether its failure was told. */
enum fymcp_ev_end {
	FYMCP_EVEND_OPEN,		/* the request runs, or ended by the server */
	FYMCP_EVEND_CANCELLED,	/* fyai cancelled it: its end is no failure */
};

enum fymcp_ev_report {
	FYMCP_EVREP_NONE,
	FYMCP_EVREP_TOLD,		/* the refusal was shown; not again */
};

/* One subscription to a type of event: an events/stream, or a poll loop. */
struct fymcp_ev_stream {
	struct fymcp_ev_stream *next;
	enum fymcp_ev_end end;
	enum fymcp_ev_report report;
	struct fyai_mcp_ctx *mcp;
	struct fyrpc_request *req;
	char *name;
	bool poll;			/* events/poll on a timer, not a stream */
	bool removed;			/* its type went: freed when it ends */
	char *poll_cursor;		/* the cursor of the last poll answer */
	long long heartbeat_ms;
	unsigned int backoff_ms;
	struct fyai_event_source *silence;	/* no message for 3 heartbeats */
	struct fyai_event_source *timer;	/* the restart, or the next poll */
};

/* A form that a server asked and the user has not answered yet. */
struct fymcp_elicit {
	struct fymcp_elicit *next;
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

enum fymcp_oauth_discovery_state {
	FYMCP_OD_RESOURCE,
	FYMCP_OD_AUTHORIZATION_SERVER,
	FYMCP_OD_REGISTER,
	FYMCP_OD_AUTHORIZE,
	FYMCP_OD_EXCHANGE,	/* the identity provider of an enterprise */
	FYMCP_OD_TOKEN,
	FYMCP_OD_COMPLETED,
	FYMCP_OD_FAILED,
	FYMCP_OD_CANCELLED,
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
struct fymcp_oauth_discovery {
	struct fyai_mcp_ctx *mcp;
	struct fymcp_startup *startup;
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
	enum fymcp_oauth_discovery_state state;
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
	void (*save_next)(struct fymcp_oauth_discovery *od);
	const char *save_fail;
};

/*
 * The legacy -32042 retry of a call:
 *   NONE   -- the call asks for pages -->  ASKING
 *   ASKING -- every page was accepted -->  SENT (final)
 */
enum fymcp_url_retry {
	FYMCP_URL_NONE,
	FYMCP_URL_ASKING,
	FYMCP_URL_SENT,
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
	struct fyrpc_request *req;
	struct fyai_event_source *wait_timer;	/* armed while FYAIMCS_WAITING */
	fyai_event_ms_t wait_deadline_ms;	/* park until then */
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
	enum fymcp_url_retry url_retry;
	int rounds;
	int pending;
	/* A task that the server made of the call (extension tasks). */
	char *task_id;
	struct fyai_event_source *task_timer;
	struct fyai_mcp_call_request *task_next;	/* mcp->task_calls */
	bool task_tracked;
};

/* fyai_mcp.c */
const char *fymcp_transport_name(enum fymcp_transport transport);
const char *fymcp_keep(struct fyai_mcp *mc, const char *s);
void fymcp_set_error(struct fyai_mcp_ctx *mcp, const char *fmt, ...);
bool fymcp_server_name_valid(const char *name);
void fymcp_ctx_init_generics(struct fyai_mcp_ctx *mcp);
struct fyai_mcp_ctx *
fymcp_find_server(struct fyai_mcp *mc, const char *name);
struct fyai_mcp_ctx *
fymcp_find_detached(struct fyai_mcp *mc, const char *name);
void fymcp_sources_publish(struct fyai_mcp *mc);
void fymcp_teardown_begin(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp);

/* fyai_mcp_conn.c */
const char *fymcp_http_user_agent(void *userdata);
int fymcp_auth_headers(struct fyai_mcp_ctx *mcp, const char *http_method,
			    struct curl_slist **headers);
bool fymcp_http_retry(void *userdata, long status, const char *challenge,
			   const char *http_method, struct curl_slist **headers);
int fymcp_http_add_headers(void *userdata,
				const char *method, fy_generic params,
				struct curl_slist **headers);
void fymcp_http_response_header(void *userdata, const char *line,
				     size_t len);
enum fymcp_startup_phase fymcp_startup_first(struct fyai_mcp_ctx *mcp);
void fymcp_startup_settle(struct fymcp_startup *su,
			       enum fymcp_server_state state);
fy_generic fymcp_client_capabilities(struct fyai_mcp_ctx *mcp,
					  struct fy_generic_builder *gb);
void fymcp_startup_collect(struct fyai_mcp_ctx *mcp, fy_generic result);
int fymcp_append_data_text(struct fyai_buf *b, const char *text, size_t n);
fy_generic fymcp_request_params_progress(struct fyai_mcp_ctx *mcp,
					      struct fy_generic_builder *gb,
					      fy_generic params,
					      long long progress);
fy_generic fymcp_request_params(struct fyai_mcp_ctx *mcp,
				     struct fy_generic_builder *gb,
				     fy_generic params);
void fymcp_startup_enter(struct fymcp_startup *su,
			      enum fymcp_startup_phase phase);
void fymcp_startup_begin(struct fyai_mcp_ctx *mcp);
int fymcp_stdio_spawn(struct fyai_mcp *mc, struct fyai_mcp_ctx *mcp,
			   fy_generic config);
struct fyrpc_conn *fymcp_stdio_conn(struct fyai_mcp *mc,
					   struct fyai_mcp_ctx *mcp);

/* fyai_mcp_catalog.c */
void fymcp_tools_relist(struct fyai_mcp_ctx *mcp);

/* fyai_mcp_authz.c */
void fymcp_oauth_secret_free(char **secretp);
void fymcp_oauth_keys_free(struct fyai_mcp_ctx *mcp);
void fymcp_oauth_refresh_release(struct fyai_mcp_ctx *mcp);
char *fymcp_auth_param(const char *challenge, const char *name);
const char *fymcp_server_auth_token(struct fyai_mcp *mc,
					 fy_generic config);
int fymcp_server_auth_mode(struct fyai_mcp *mc, fy_generic config,
				enum fymcp_auth_mode *modep);
int fymcp_oauth_configure_client(struct fyai_mcp *mc,
				      struct fyai_mcp_ctx *mcp,
				      fy_generic auth);
void fymcp_oauth_discovery_destroy(struct fymcp_oauth_discovery *od);
void fymcp_oauth_hint_union(struct fyai_mcp_ctx *mcp, const char *more);
void fymcp_oauth_hint_set(struct fyai_mcp_ctx *mcp, char *scope);
char *fymcp_oauth_resource_url(const char *endpoint);
int fymcp_oauth_bearer_set(struct fyai_mcp_ctx *mcp, const char *token);
int fymcp_oauth_discovery_start(struct fymcp_startup *su);
int fymcp_oauth_recovery_begin(struct fyai_mcp_ctx *mcp);

/* fyai_mcp_events.c */
void fymcp_events_subscribe(struct fyai_mcp_ctx *mcp);
void fymcp_ev_streams_release(struct fyai_mcp_ctx *mcp);
void fymcp_listen_release(struct fyai_mcp_ctx *mcp);
void fymcp_subscribe(struct fyai_mcp_ctx *mcp);
void fymcp_channel_configure(struct fyai_mcp_ctx *mcp, fy_generic config);
void fymcp_channel_negotiated(struct fyai_mcp_ctx *mcp, fy_generic result);
void fymcp_channel_message(struct fyai_mcp_ctx *mcp, fy_generic params);
void fymcp_events_negotiated(struct fyai_mcp_ctx *mcp);
fy_generic fymcp_events_collect(struct fyai_mcp_ctx *mcp,
				     fy_generic kinds, fy_generic result);
void fymcp_events_relist(struct fyai_mcp_ctx *mcp);
void fymcp_events_release_keep(struct fyai_mcp_ctx *mcp, bool keep);
void fymcp_events_release(struct fyai_mcp_ctx *mcp);
bool fymcp_action_bound(struct fyai_mcp_ctx *mcp, const char *tool);
void fymcp_actions_apply(struct fyai_mcp_ctx *mcp);
fy_generic fymcp_action_args(struct fyai_mcp_ctx *mcp,
				  struct fy_generic_builder *gb,
				  const char *tool, fy_generic args,
				  const char **idp, char **whyp);
void fymcp_event_answered(struct fyai_mcp *mc, const char *server,
			       const char *id);

/* fyai_mcp_host.c */
fy_generic fymcp_roots(struct fyai_mcp_ctx *mcp,
			    struct fy_generic_builder *gb);
struct fy_generic_builder *fymcp_object_builder(struct fyai_mcp *mc);
void fymcp_elicit_release(struct fyai_mcp_ctx *mcp);
void fymcp_elicit_close_for(struct fyai_mcp_ctx *mcp, void *cbdata);
fy_generic fymcp_elicit_create(struct fyai_mcp_ctx *mcp, fy_generic params,
				    fy_generic id, struct fy_generic_builder *gb,
				    void (*cb)(void *, const char *, fy_generic),
				    void *cbdata, const char *key);
fy_generic fymcp_serve(struct fyrpc_conn *conn, const char *method,
			    fy_generic params, fy_generic id, void *userdata,
			    fy_generic *errorp);

/* fyai_mcp_call.c */
fy_generic fymcp_task_ids(struct fyai_mcp_ctx *mcp,
			       struct fy_generic_builder *gb);
void fymcp_task_notified(struct fyai_mcp_ctx *mcp, const char *task_id);

/* The component that a connection stands on; many connections stand on one. */
static inline struct fyai_mcp *fymcp_owner(const struct fyai_mcp_ctx *mcp)
{
	return mcp->owner;
}

static inline struct fyai_mcp_options fymcp_options(const struct fyai_mcp *mc)
{
	/* A host sets what it has. A zeroed generic is not an invalid one. */
	struct fyai_mcp_options options = {
		.servers = fy_invalid,
		.controller = fy_invalid,
		.sources = fy_invalid,
		.sources_attach = fy_invalid,
	};

	mc->host->options(mc->host_data, &options);
	return options;
}

/* The builder of what stays for the session. */
static inline struct fy_generic_builder *fymcp_gb(const struct fyai_mcp *mc)
{
	return fymcp_options(mc).gb;
}

/* The builder of the tools and kinds. */
static inline struct fy_generic_builder *fymcp_arena_gb(const struct fyai_mcp *mc)
{
	return fymcp_options(mc).arena;
}

/* The feed of a server is of the host of its component. */
static inline const struct fyai_mcp_feed_ops *
fymcp_feed(const struct fyai_mcp_ctx *mcp)
{
	return mcp->owner->host->feed;
}

static inline fy_generic fymcp_kinds(const struct fyai_mcp_ctx *mcp)
{
	return fymcp_feed(mcp)->kinds(mcp->feed);
}

int fymcp_feed_open(struct fyai_mcp_ctx *mcp);

#endif
