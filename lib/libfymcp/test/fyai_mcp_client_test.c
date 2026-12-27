/*
 * fyai_mcp_client_test.c - tests of the MCP client over HTTP
 *
 * The client runs against the mock server of libfynet, with a host that keeps
 * one token record in memory, reaches no user and routes no event.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>

#include "fyai_curl.h"
#include "fyai_event.h"
#include "fyai_http_mock.h"
#include "fyai_jose.h"
#include "fyai_json.h"
#include "fyai_loop.h"
#include "fyai_mcp.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transient.h"
#include "libfydiag.h"

#include "../../libfyauth/test/fyai_jws_test.h"

FYAI_TEST_ENTRY(mcp_client, modern, mcp_client_modern)
FYAI_TEST_ENTRY(mcp_client, legacy, mcp_client_legacy)
FYAI_TEST_ENTRY(mcp_client, progress, mcp_client_progress)
FYAI_TEST_ENTRY(mcp_client, tool_error, mcp_client_tool_error)
FYAI_TEST_ENTRY(mcp_client, oauth_secret, mcp_client_oauth_secret)
FYAI_TEST_ENTRY(mcp_client, oauth_key, mcp_client_oauth_key)

#define TEST_BOUND_MS 5000

#define SSE_TYPE "Content-Type: text/event-stream\r\n"

/* The state of one test: the host of the client and the server. */
struct client_test {
	struct fyai_diag *diag;
	struct fyai_loop *loop;
	struct fyai_curl_pump *pump;
	/* The working builder, and the builder of a turn that stacks on it. */
	struct fy_allocator *work_allocator;
	struct fy_generic_builder *work_gb;
	struct fyai_transient transient;
	struct fyai_mcp mcp;
	struct fyai_http_mock web;
	bool legacy;			/* the server knows initialize only */
	/* The server takes a token of its own only; how the client gets one. */
	enum { OAUTH_NONE, OAUTH_SECRET, OAUTH_KEY } oauth;
	EVP_PKEY *key;			/* of the client assertion */
	bool assertion_ok;		/* the server verified it */
	char *record;			/* the token store of the host */
	fy_generic servers;
	unsigned int published;
	char answer[1024];		/* the body that the server sends */
};

/* ---- the host -------------------------------------------------------------- */

struct fyai_mcp_feed {
	int unused;
};

static struct fyai_mcp_feed *feed_create(void *data, struct fyai_mcp *mc,
					 struct fyai_mcp_ctx *server)
{
	(void)data; (void)mc; (void)server;
	return calloc(1, sizeof(struct fyai_mcp_feed));
}

static void feed_destroy(struct fyai_mcp_feed *feed)
{
	free(feed);
}

static void feed_nothing(struct fyai_mcp_feed *feed)
{
	(void)feed;
}

static int feed_policy(struct fyai_mcp_feed *feed, fy_generic config)
{
	(void)feed; (void)config;
	return 0;
}

static void feed_set_window(struct fyai_mcp_feed *feed, long long window)
{
	(void)feed; (void)window;
}

static unsigned int feed_count(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return 0;
}

static void feed_set_per_kind(struct fyai_mcp_feed *feed, bool per_kind)
{
	(void)feed; (void)per_kind;
}

static const char *feed_cursor(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return NULL;
}

static void feed_stats(struct fyai_mcp_feed *feed,
		       struct fyai_mcp_feed_stats *stats)
{
	(void)feed;
	memset(stats, 0, sizeof(*stats));
}

static void feed_load_cursor(struct fyai_mcp_feed *feed, const char *name)
{
	(void)feed; (void)name;
}

static void feed_set_kinds(struct fyai_mcp_feed *feed, fy_generic kinds,
			   bool listed)
{
	(void)feed; (void)kinds; (void)listed;
}

static fy_generic feed_kinds(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return fy_invalid;
}

static bool feed_listed(struct fyai_mcp_feed *feed)
{
	(void)feed;
	return false;
}

static bool feed_record(struct fyai_mcp_feed *feed, unsigned int i,
			struct fyai_mcp_record *record)
{
	(void)feed; (void)i; (void)record;
	return false;
}

static void host_options(void *data, struct fyai_mcp_options *options)
{
	struct client_test *t = data;

	options->gb = t->work_gb;
	options->arena = t->work_gb;
	options->pump = t->pump;
	options->user_agent = "test";
	options->servers = t->servers;
	options->protocol = "auto";
	options->protocol_version = "2026-07-28";
	options->timeout = 5;
	options->probe_timeout = 5;
	options->mrtr_rounds = 4;
	options->enabled = true;
}

static struct fyrpc_cfg host_rpc_cfg(void *data)
{
	struct client_test *t = data;
	struct fyrpc_cfg cfg = {
		.diag = t->diag,
		.loop = t->loop,
		.transient = &t->transient,
	};

	return cfg;
}

static void host_log(void *data, fy_generic record)
{
	(void)data; (void)record;
}

static void host_published(void *data)
{
	struct client_test *t = data;

	t->published++;
}

static int host_apply(void *data)
{
	(void)data;
	return 0;
}

static bool host_no(void *data)
{
	(void)data;
	return false;
}

static void host_hold(void *data, bool hold)
{
	(void)data; (void)hold;
}

static const char *host_env(void *data, const char *name)
{
	(void)data; (void)name;
	return NULL;
}

static struct fy_generic_builder *host_rows_begin(void *data)
{
	struct client_test *t = data;

	return t->transient.gb;
}

static void host_rows_show(void *data, fy_generic rows)
{
	(void)data; (void)rows;
}

static fy_generic host_skills(void *data, struct fy_generic_builder *gb,
			      const char *server, fy_generic list,
			      fy_generic skills)
{
	(void)data; (void)gb; (void)server; (void)skills;
	return list;
}

static char *host_record_load(void *data, const char *name)
{
	struct client_test *t = data;

	(void)name;
	return t->record ? strdup(t->record) : NULL;
}

static int host_record_save(void *data, const char *name, const char *json)
{
	struct client_test *t = data;

	(void)name;
	free(t->record);
	t->record = strdup(json);
	return t->record ? 0 : -1;
}

/* The secret of the client: a text, or the PEM of its key. */
static char *host_secret(void *data, fy_generic ref)
{
	struct client_test *t = data;

	(void)ref;
	return t->oauth == OAUTH_KEY ? fyai_jose_key_pem(t->key) :
				       strdup("hush");
}

/* No item of a result is an image. */
static fy_generic host_image(void *data, struct fy_generic_builder *gb,
			     fy_generic item)
{
	(void)data; (void)gb; (void)item;
	return fy_invalid;
}

/* ---- the server ------------------------------------------------------------ */

#define TOKEN "token-1"

/* Whether the form of @body carries an assertion that the client signed. */
static bool assertion_signed(struct client_test *t, const char *body)
{
	const char *at = strstr(body, "client_assertion=");
	char jwt[1024];

	if (!at)
		return false;
	at += strlen("client_assertion=");
	snprintf(jwt, sizeof(jwt), "%.*s", (int)strcspn(at, "&"), at);
	return jws_verifies(t->key, jwt);
}

/* The metadata and the token endpoint; false for a request of MCP. */
static bool serve_oauth(struct client_test *t, const struct fyai_http_seen *req,
			struct fyai_http_answer *a)
{
	const char *host = t->web.bound;

	a->status = 200;
	a->body = t->answer;
	if (strstr(req->target, "oauth-protected-resource")) {
		snprintf(t->answer, sizeof(t->answer),
			 "{\"resource\":\"%s\","
			 "\"authorization_servers\":[\"http://%s\"]}",
			 t->web.url, host);
	} else if (strstr(req->target, "oauth-authorization-server")) {
		snprintf(t->answer, sizeof(t->answer),
			 "{\"issuer\":\"http://%s\","
			 "\"authorization_endpoint\":\"http://%s/authorize\","
			 "\"token_endpoint\":\"http://%s/token\","
			 "\"code_challenge_methods_supported\":[\"S256\"]}",
			 host, host, host);
	} else if (!strcmp(req->target, "/token")) {
		if (t->oauth == OAUTH_KEY)
			t->assertion_ok = assertion_signed(t, req->body);
		snprintf(t->answer, sizeof(t->answer),
			 "{\"access_token\":\"" TOKEN "\","
			 "\"token_type\":\"Bearer\",\"expires_in\":3600}");
	} else if (strcmp(req->bearer, TOKEN)) {
		a->status = 401;
		snprintf(t->answer, sizeof(t->answer),
			 "Content-Type: application/json\r\n"
			 "WWW-Authenticate: Bearer resource_metadata="
			 "\"%s.well-known/oauth-protected-resource\"\r\n",
			 t->web.url);
		a->headers = t->answer;
		a->body = "{}";
	} else {
		return false;
	}
	return true;
}

static bool serve(void *data, const struct fyai_http_seen *req,
		  struct fyai_http_answer *a)
{
	struct client_test *t = data;
	struct fy_generic_builder *gb = t->work_gb;
	const char *method, *tool, *result, *headers = NULL;
	fy_generic frame, id;
	long long n;

	if (t->oauth != OAUTH_NONE && serve_oauth(t, req, a))
		return true;
	a->status = 200;
	if (strcmp(req->method, "POST")) {
		/* The end of a legacy session; no stream to listen to. */
		a->status = strcmp(req->method, "DELETE") ? 405 : 200;
		return true;
	}
	frame = fyut_parse_json_string(gb, req->body);
	FYAI_TCHECK(fy_is_mapping(frame));
	method = fy_get(frame, "method", "");
	id = fy_get(frame, "id", fy_invalid);
	if (!fy_is_valid(id)) {
		a->status = 202;
		return true;
	}
	n = fy_cast(id, 0LL);

	if (!strcmp(method, "server/discover") && !t->legacy) {
		result = "{\"resultType\":\"complete\","
			 "\"supportedVersions\":[\"2026-07-28\"],"
			 "\"capabilities\":{\"tools\":{}}}";
	} else if (!strcmp(method, "initialize")) {
		result = "{\"protocolVersion\":\"2025-06-18\","
			 "\"capabilities\":{\"tools\":{}},"
			 "\"serverInfo\":{\"name\":\"mock\",\"version\":\"1\"}}";
		headers = "Content-Type: application/json\r\n"
			  "Mcp-Session-Id: S1\r\n";
	} else if (!strcmp(method, "tools/list")) {
		result = "{\"resultType\":\"complete\",\"tools\":["
			 "{\"name\":\"echo\",\"inputSchema\":{\"type\":\"object\"}},"
			 "{\"name\":\"slow\",\"inputSchema\":{\"type\":\"object\"}},"
			 "{\"name\":\"fail\",\"inputSchema\":{\"type\":\"object\"}}]}";
	} else if (!strcmp(method, "tools/call")) {
		tool = fy_get(fy_get(frame, "params", fy_invalid), "name", "");
		if (!strcmp(tool, "fail")) {
			result = "{\"resultType\":\"complete\",\"isError\":true,"
				 "\"content\":[{\"type\":\"text\","
				 "\"text\":\"it broke\"}]}";
		} else {
			result = "{\"resultType\":\"complete\",\"content\":"
				 "[{\"type\":\"text\",\"text\":\"done\"}]}";
		}
		if (!strcmp(tool, "slow")) {
			snprintf(t->answer, sizeof(t->answer),
				 "data: {\"jsonrpc\":\"2.0\","
				 "\"method\":\"notifications/progress\","
				 "\"params\":{\"progressToken\":%lld,"
				 "\"progress\":1,\"total\":2}}\n\n"
				 "data: {\"jsonrpc\":\"2.0\",\"id\":%lld,"
				 "\"result\":%s}\n\n", n, n, result);
			a->body = t->answer;
			a->headers = SSE_TYPE;
			a->stream = true;
			a->cut = true;
			return true;
		}
	} else {
		snprintf(t->answer, sizeof(t->answer),
			 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"error\":"
			 "{\"code\":-32601,\"message\":\"no\"}}", n);
		a->body = t->answer;
		return true;
	}
	snprintf(t->answer, sizeof(t->answer),
		 "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":%s}", n, result);
	a->body = t->answer;
	a->headers = headers;
	return true;
}

/* ---- the tests ------------------------------------------------------------- */

static struct fyai_event_loop *loop(struct client_test *t)
{
	struct fyai_event_loop *el = fyai_loop_get(t->loop);

	FYAI_TCHECK(el);
	return el;
}

/* How often the server got a request whose body names @method. */
static unsigned int seen(const struct client_test *t, const char *method)
{
	unsigned int count = 0;
	size_t i;

	for (i = 0; i < t->web.nseen; i++)
		if (strstr(t->web.seen[i].body, method))
			count++;
	return count;
}

/* Call @tool and wait for its end. */
static fy_generic call(struct client_test *t, const char *tool, bool *okp)
{
	struct fyai_mcp_call_request *request;
	fyai_event_ms_t end = fyai_event_now_ms() + TEST_BOUND_MS;
	fy_generic result;

	request = fyai_mcp_call_submit(&t->mcp, tool, fy_map_empty, NULL, NULL);
	FYAI_TCHECK(request);
	while (!fyai_mcp_call_done(request) && fyai_event_now_ms() < end)
		FYAI_TCHECK(fyai_event_loop_step(loop(t), 100) >= 0);
	FYAI_TCHECK(fyai_mcp_call_done(request));
	result = fyai_mcp_call_collect(request, okp);
	FYAI_TCHECK(fy_is_valid(result));
	result = fy_gb_internalize(t->work_gb, result);
	fyai_mcp_call_destroy(request);
	return result;
}

/* Whether the text of @result holds @text. */
static bool result_says(struct client_test *t, fy_generic result,
			const char *text)
{
	const char *json = fyut_emit_json_string(t->work_gb, result);

	return json && strstr(json, text);
}

static void test_modern(struct client_test *t)
{
	bool ok = false;
	fy_generic result;

	FYAI_TCHECK(t->published == 1);
	FYAI_TCHECK(fyai_mcp_has_server(&t->mcp, "web"));
	FYAI_TCHECK(result_says(t, fyai_mcp_tools(&t->mcp), "mcp__web__echo"));
	FYAI_TCHECK(seen(t, "server/discover") == 1);
	FYAI_TCHECK(seen(t, "initialize") == 0);

	result = call(t, "mcp__web__echo", &ok);
	FYAI_TCHECK(ok && result_says(t, result, "done"));
}

/* A server without discover gets initialize, and its session is kept. */
static void test_legacy(struct client_test *t)
{
	char session[16];
	bool ok = false;
	fy_generic result;
	size_t last;

	FYAI_TCHECK(seen(t, "\"initialize\"") == 1);
	FYAI_TCHECK(seen(t, "notifications/initialized") == 1);

	result = call(t, "mcp__web__echo", &ok);
	FYAI_TCHECK(ok && result_says(t, result, "done"));
	last = t->web.nseen - 1;
	FYAI_TCHECK(fyai_http_mock_header(&t->web, last, "Mcp-Session-Id",
					  session, sizeof(session)));
	FYAI_TCHECK(!strcmp(session, "S1"));

	/* The end of the client ends the session. */
	fyai_mcp_cleanup(&t->mcp);
	FYAI_TCHECK(!strcmp(t->web.seen[t->web.nseen - 1].method, "DELETE"));
}

/* An answer as an event stream, with progress before the result. */
static void test_progress(struct client_test *t)
{
	bool ok = false;
	fy_generic result;

	result = call(t, "mcp__web__slow", &ok);
	FYAI_TCHECK(ok && result_says(t, result, "done"));
}

static void test_tool_error(struct client_test *t)
{
	bool ok = true;
	fy_generic result;

	result = call(t, "mcp__web__fail", &ok);
	FYAI_TCHECK(!ok && result_says(t, result, "it broke"));
}

/* The first request for a token, or NULL. */
static const struct fyai_http_seen *token_request(const struct client_test *t)
{
	size_t i;

	for (i = 0; i < t->web.nseen; i++)
		if (!strcmp(t->web.seen[i].target, "/token"))
			return &t->web.seen[i];
	return NULL;
}

/* A refused client gets a token with its credential and calls a tool. */
static void test_oauth(struct client_test *t)
{
	const struct fyai_http_seen *req = token_request(t);
	bool ok = false;
	fy_generic result;

	FYAI_TCHECK(req);
	FYAI_TCHECK(strstr(req->body, "grant_type=client_credentials"));
	FYAI_TCHECK(strstr(req->body, "client_id=me"));
	if (t->oauth == OAUTH_SECRET)
		FYAI_TCHECK(strstr(req->body, "client_secret=hush"));
	else
		FYAI_TCHECK(t->assertion_ok);
	FYAI_TCHECK(t->record && strstr(t->record, TOKEN));

	result = call(t, "mcp__web__echo", &ok);
	FYAI_TCHECK(ok && result_says(t, result, "done"));
	FYAI_TCHECK(!strcmp(t->web.seen[t->web.nseen - 1].bearer, TOKEN));
}

/* The entry of the server, with the authorization that @t asks for. */
static fy_generic server_entry(struct client_test *t)
{
	struct fy_generic_builder *gb = t->work_gb;
	fy_generic ref, client;

	if (t->oauth == OAUTH_NONE)
		return fy_mapping(gb, "endpoint", (const char *)t->web.url);
	ref = fy_mapping(gb, "type", "env", "value", "SECRET");
	client = fy_mapping(gb, "id", "me",
			    t->oauth == OAUTH_KEY ? "private_key" : "secret",
			    ref);
	return fy_mapping(gb, "endpoint", (const char *)t->web.url,
			  "auth", fy_mapping(gb, "type", "oauth",
					     "grant", "client_credentials",
					     "dpop", false, "client", client));
}

/* Run one test with a client that is connected to a server of its own. */
static int client_run(void (*testfn)(struct client_test *t), bool legacy,
		      int oauth)
{
	struct client_test t = { .legacy = legacy, .oauth = oauth };
	struct fy_auto_allocator_cfg acfg = {
		.scenario = FYAST_PER_TAG_FREE_DEDUP,
	};
	struct fy_generic_builder_cfg gbc = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
			 FYGBCF_CREATE_TAG,
	};
	/* The server sends no events, so the rest of a feed is never asked. */
	const struct fyai_mcp_feed_ops test_feed = {
		.create = feed_create,
		.destroy = feed_destroy,
		.drop_waiting = feed_nothing,
		.release = feed_nothing,
		.policy = feed_policy,
		.distrust = feed_nothing,
		.set_window = feed_set_window,
		.window = feed_count,
		.credits = feed_count,
		.refill = feed_nothing,
		.paused = feed_nothing,
		.set_per_kind = feed_set_per_kind,
		.load_cursor = feed_load_cursor,
		.cursor = feed_cursor,
		.stats = feed_stats,
		.set_kinds = feed_set_kinds,
		.kinds = feed_kinds,
		.listed = feed_listed,
		.record = feed_record,
	};
	/* What needs a user or a child process is not there. */
	const struct fyai_mcp_host test_host = {
		.options = host_options,
		.record_load = host_record_load,
		.record_save = host_record_save,
		.secret = host_secret,
		.rpc_cfg = host_rpc_cfg,
		.log = host_log,
		.tools_published = host_published,
		.tools_apply = host_apply,
		.can_elicit = host_no,
		.may_ask = host_no,
		.batch = host_no,
		.hold = host_hold,
		.env = host_env,
		.rows_begin = host_rows_begin,
		.rows_show = host_rows_show,
		.image = host_image,
		.skills_collect = host_skills,
		.feed = &test_feed,
	};

	FYAI_TCHECK(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
	t.diag = fyai_diag_create();
	t.loop = fyai_loop_create(t.diag);
	FYAI_TCHECK(t.diag && t.loop);
	t.pump = fyai_curl_pump_create(t.loop, t.diag);
	FYAI_TCHECK(t.pump);
	fyai_transient_init(&t.transient);
	t.transient.parent_gb = &t.work_gb;
	t.work_allocator = fy_allocator_create("auto", &acfg);
	gbc.allocator = t.work_allocator;
	t.work_gb = fy_generic_builder_create(&gbc);
	FYAI_TCHECK(t.work_gb);
	FYAI_TCHECK(!fyai_transient_setup(&t.transient));

	fyai_http_mock_start(&t.web, loop(&t), t.diag, NULL, 0);
	t.web.handler = serve;
	t.web.data = &t;
	if (t.oauth == OAUTH_KEY) {
		t.key = fyai_jose_key_new();
		FYAI_TCHECK(t.key);
	}
	t.servers = fy_mapping(t.work_gb, "web", server_entry(&t));

	fyai_mcp_state_init(&t.mcp, t.loop, &t.transient, t.diag);
	fyai_mcp_set_host(&t.mcp, &test_host, &t);
	FYAI_TCHECK(!fyai_mcp_refresh(&t.mcp));

	testfn(&t);

	fyai_mcp_cleanup(&t.mcp);
	FYAI_TCHECK(!t.web.extra);
	fyai_http_mock_stop(&t.web);
	fyai_diag_drain(t.diag);
	fyai_curl_pump_destroy(t.pump);
	fyai_loop_destroy(t.loop);
	fyai_diag_destroy(t.diag);
	fyai_transient_cleanup(&t.transient);
	fy_generic_builder_destroy(t.work_gb);
	fy_allocator_destroy(t.work_allocator);
	curl_global_cleanup();
	EVP_PKEY_free(t.key);
	free(t.record);
	return 0;
}

int mcp_client_modern(void)
{
	return client_run(test_modern, false, OAUTH_NONE);
}

int mcp_client_legacy(void)
{
	return client_run(test_legacy, true, OAUTH_NONE);
}

int mcp_client_progress(void)
{
	return client_run(test_progress, false, OAUTH_NONE);
}

int mcp_client_tool_error(void)
{
	return client_run(test_tool_error, false, OAUTH_NONE);
}

int mcp_client_oauth_secret(void)
{
	return client_run(test_oauth, false, OAUTH_SECRET);
}

int mcp_client_oauth_key(void)
{
	return client_run(test_oauth, false, OAUTH_KEY);
}
