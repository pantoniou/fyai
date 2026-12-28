/*
 * fyai_mcp_authz_test.c - authorization of a server over HTTP
 *
 * The mock server is the MCP server, its authorization server and the
 * identity provider of an enterprise.
 *
 * Copyright (c) 2026 Pantelis Antoniou
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <openssl/evp.h>

#include "fyai_base64.h"
#include "fyai_jose.h"
#include "fyai_mcp_grant.h"
#include "fyai_mcp_harness.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(mcp_authz, code_registration, mcp_authz_code_registration)
FYAI_TEST_ENTRY(mcp_authz, code_client, mcp_authz_code_client)
FYAI_TEST_ENTRY(mcp_authz, code_methods, mcp_authz_code_methods)
FYAI_TEST_ENTRY(mcp_authz, metadata_document, mcp_authz_metadata_document)
FYAI_TEST_ENTRY(mcp_authz, discovery_failures, mcp_authz_discovery_failures)
FYAI_TEST_ENTRY(mcp_authz, redirect_failures, mcp_authz_redirect_failures)
FYAI_TEST_ENTRY(mcp_authz, fallbacks, mcp_authz_fallbacks)
FYAI_TEST_ENTRY(mcp_authz, stored, mcp_authz_stored)
FYAI_TEST_ENTRY(mcp_authz, refresh_start, mcp_authz_refresh_start)
FYAI_TEST_ENTRY(mcp_authz, refresh_timer, mcp_authz_refresh_timer)
FYAI_TEST_ENTRY(mcp_authz, refused_call, mcp_authz_refused_call)
FYAI_TEST_ENTRY(mcp_authz, step_up, mcp_authz_step_up)
FYAI_TEST_ENTRY(mcp_authz, login_logout, mcp_authz_login_logout)
FYAI_TEST_ENTRY(mcp_authz, login_supersedes, mcp_authz_login_supersedes)
FYAI_TEST_ENTRY(mcp_authz, grants, mcp_authz_grants)
FYAI_TEST_ENTRY(mcp_authz, dpop, mcp_authz_dpop)
FYAI_TEST_ENTRY(mcp_authz, store_busy, mcp_authz_store_busy)
FYAI_TEST_ENTRY(mcp_authz, configuration, mcp_authz_configuration)
FYAI_TEST_ENTRY(mcp_authz, bearer, mcp_authz_bearer)
FYAI_TEST_ENTRY(mcp_authz, grant_forms, mcp_authz_grant_forms)

#define RECORD "mcp-auth-web.json"

/* The authorization that a test asks for. */
#define CODE_AUTH "{type: oauth, allow_browser: true}"
#define CC_AUTH \
	"{type: oauth, grant: client_credentials, dpop: false, " \
	"client: {id: me, secret: {type: env, value: SECRET}}}"

struct oauth_route {
	const char *resource;		/* NULL: the server */
	const char *resource_doc;	/* the whole document, or NULL */
	int resource_status;
	int as_status;
	const char *as_doc;		/* the whole document, or NULL */
	const char *as_extra;		/* more members, with a comma first */
	const char *issuer;		/* NULL: the server */
	bool no_s256;
	const char *register_doc;
	int register_status;
	const char *token_doc;		/* NULL: the token of the server */
	int token_status;
	const char *expires_in;
	const char *refresh_token;	/* NULL: refresh-1 */
	const char *token_type;
	const char *exchange_doc;
	/* The token that the MCP server takes, "token-N". */
	unsigned int generation, issued;
	/* Refuse tools/call with insufficient_scope this many times. */
	unsigned int forbid;
	bool dpop_nonce_token;		/* the token endpoint asks a nonce */
	bool dpop_nonce_server;		/* and the MCP server */
	char challenge_extra[128];
};

static bool oauth_serve(struct mt *t, const struct mt_req *r,
			struct fyai_http_answer *a)
{
	struct oauth_route *o = t->route_data;
	const char *host = t->web.bound, *target = r->http->target;
	const struct mt_seen *s = &t->log[t->nlog - 1];
	char body[2048], headers[512], line[128];
	unsigned int gen;

	if (strstr(target, "oauth-protected-resource")) {
		if (o->resource_status)
			return mt_status_answer(t, a, o->resource_status, NULL,
						"{}");
		if (o->resource_doc)
			return mt_status_answer(t, a, 200, NULL,
						o->resource_doc);
		snprintf(body, sizeof(body), "{\"resource\":\"%s\","
			 "\"authorization_servers\":[\"http://%s\"],"
			 "\"scopes_supported\":[\"sa\",\"sb\"]}",
			 o->resource ? o->resource : t->web.url, host);
		return mt_status_answer(t, a, 200, NULL, body);
	}
	if (strstr(target, "oauth-authorization-server") ||
	    strstr(target, "openid-configuration")) {
		if (o->as_status)
			return mt_status_answer(t, a, o->as_status, NULL, "{}");
		if (o->as_doc)
			return mt_status_answer(t, a, 200, NULL, o->as_doc);
		snprintf(body, sizeof(body),
			 "{\"issuer\":\"%s%s\","
			 "\"authorization_endpoint\":\"http://%s/authorize\","
			 "\"token_endpoint\":\"http://%s/token\","
			 "\"registration_endpoint\":\"http://%s/register\""
			 "%s%s}",
			 o->issuer ? o->issuer : "http://",
			 o->issuer ? "" : host, host, host, host,
			 o->no_s256 ? "" :
			 ",\"code_challenge_methods_supported\":[\"S256\"]",
			 o->as_extra ? o->as_extra : "");
		return mt_status_answer(t, a, 200, NULL, body);
	}
	if (!strcmp(target, "/register")) {
		return mt_status_answer(t, a, o->register_status ?
			o->register_status : 201, NULL, o->register_doc ?
			o->register_doc : "{\"client_id\":\"reg-1\"}");
	}
	if (!strcmp(target, "/idp"))
		return mt_status_answer(t, a, 200, NULL, o->exchange_doc ?
			o->exchange_doc : "{\"access_token\":\"id-jag-1\"}");
	if (!strcmp(target, "/token")) {
		if (o->dpop_nonce_token && !strstr(s->headers, "DPoP: ")) {
			return mt_status_answer(t, a, 400, NULL,
						"{\"error\":\"no proof\"}");
		}
		if (o->dpop_nonce_token) {
			o->dpop_nonce_token = false;
			return mt_status_answer(t, a, 400, MT_JSON_TYPE
				"DPoP-Nonce: as-nonce-1\r\n",
				"{\"error\":\"use_dpop_nonce\"}");
		}
		if (o->token_status)
			return mt_status_answer(t, a, o->token_status, NULL,
						"{\"error\":\"denied\"}");
		if (o->token_doc)
			return mt_status_answer(t, a, 200, NULL, o->token_doc);
		o->generation = ++o->issued;
		snprintf(body, sizeof(body),
			 "{\"access_token\":\"token-%u\",\"token_type\":\"%s\","
			 "\"refresh_token\":\"%s\",\"expires_in\":%s}",
			 o->generation,
			 o->token_type ? o->token_type : "Bearer",
			 o->refresh_token ? o->refresh_token : "refresh-1",
			 o->expires_in ? o->expires_in : "3600");
		return mt_status_answer(t, a, 200, NULL, body);
	}
	/* The MCP server: it takes its current token only. */
	gen = o->generation;
	snprintf(line, sizeof(line), "Authorization: %s token-%u",
		 o->token_type ? o->token_type : "Bearer", gen);
	if (strcmp(r->http->method, "DELETE") && (!gen || !mt_header(s, line))) {
		snprintf(headers, sizeof(headers), MT_JSON_TYPE
			 "WWW-Authenticate: Bearer %sresource_metadata="
			 "\"%s.well-known/oauth-protected-resource\"\r\n",
			 o->challenge_extra, t->web.url);
		return mt_status_answer(t, a, 401, headers, "{}");
	}
	if (o->dpop_nonce_server && !strcmp(r->rpc, "tools/call")) {
		o->dpop_nonce_server = false;
		return mt_status_answer(t, a, 401, MT_JSON_TYPE
			"DPoP-Nonce: rs-nonce-1\r\n"
			"WWW-Authenticate: DPoP error=\"use_dpop_nonce\"\r\n",
			"{}");
	}
	if (o->forbid && !strcmp(r->rpc, "tools/call")) {
		o->forbid--;
		return mt_status_answer(t, a, 403, MT_JSON_TYPE
			"WWW-Authenticate: Bearer error=\"insufficient_scope\","
			" scope=\"sb admin\"\r\n", "{}");
	}
	return false;
}

/* A client of one server with the authorization @auth, not yet connected. */
static struct mt *prepare(struct oauth_route *o, const char *auth,
			  const char *more)
{
	struct mt *t = mt_new();
	char yaml[1024];

	mt_serve(t);
	t->legacy = false;
	t->route = oauth_serve;
	t->route_data = o;
	t->auto_redirect = true;
	snprintf(yaml, sizeof(yaml), "{web: {endpoint: \"$URL\"%s, auth: %s}}",
		 more ? more : "", auth);
	t->servers = mt_yaml(t, yaml);
	return t;
}

static struct mt *connected(struct oauth_route *o, const char *auth)
{
	struct mt *t = prepare(o, auth, NULL);

	FYAI_TCHECK(!mt_connect(t));
	return t;
}

static const char *auth_state(struct mt *t)
{
	return fy_gb_intern_string(t->gb,
			fy_get(mt_status(t, "web"), "auth", ""));
}

static void ready(struct mt *t)
{
	FYAI_TCHECK(!strcmp(mt_state(t, "web"), "ready"));
}

/* The server is down, and its error says @why. */
static void failed(struct mt *t, const char *why)
{
	FYAI_TCHECK(!strcmp(mt_state(t, "web"), "failed"));
	FYAI_TCHECK(strstr(mt_error_text(t, "web"), why));
}

static void calls(struct mt *t)
{
	const char *out;
	bool ok = false;

	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
}

/* The value of the form field @name of @body, as it was sent. */
static bool field(const char *body, const char *name, char *out, size_t size)
{
	const char *p = body;
	size_t len = strlen(name);

	while (p) {
		if (!strncmp(p, name, len) && p[len] == '=') {
			p += len + 1;
			snprintf(out, size, "%.*s", (int)strcspn(p, "&"), p);
			return true;
		}
		p = strchr(p, '&');
		if (p)
			p++;
	}
	return false;
}

/* ---- the authorization code flow ------------------------------------------- */

int mcp_authz_code_registration(void)
{
	struct oauth_route o = { 0 };
	struct mt *t = connected(&o, CODE_AUTH);
	char state[128], challenge[128], verifier[128], uri[256], v[256];
	unsigned char digest[EVP_MAX_MD_SIZE];
	const struct mt_seen *token, *reg;
	unsigned int len = 0;
	char *expect;

	ready(t);
	FYAI_TCHECK(t->auth_urls == 1);
	FYAI_TCHECK(strstr(t->auth_url, "/authorize?response_type=code"));
	FYAI_TCHECK(mt_auth_param(t, "client_id", v, sizeof(v)) &&
		    !strcmp(v, "reg-1"));
	FYAI_TCHECK(mt_auth_param(t, "code_challenge_method", v, sizeof(v)) &&
		    !strcmp(v, "S256"));
	FYAI_TCHECK(mt_auth_param(t, "state", state, sizeof(state)) && *state);
	FYAI_TCHECK(mt_auth_param(t, "code_challenge", challenge,
				  sizeof(challenge)));
	FYAI_TCHECK(mt_auth_param(t, "redirect_uri", uri, sizeof(uri)));
	FYAI_TCHECK(strstr(uri, "http://127.0.0.1:") == uri);
	FYAI_TCHECK(strstr(uri, "/mcp/oauth/callback"));
	/* The scopes that the resource names are asked for. */
	FYAI_TCHECK(mt_auth_param(t, "scope", v, sizeof(v)) &&
		    !strcmp(v, "sa sb"));
	FYAI_TCHECK(mt_auth_param(t, "resource", v, sizeof(v)) &&
		    !strcmp(v, t->web.url));

	reg = mt_target(t, "/register", 0);
	FYAI_TCHECK(reg && strstr(reg->body, "\"client_name\":\"fyai\""));
	FYAI_TCHECK(strstr(reg->body, uri) ||
		    strstr(reg->body, "mcp\\/oauth"));

	token = mt_target(t, "/token", 0);
	FYAI_TCHECK(token && strstr(token->body,
				    "grant_type=authorization_code&code=abc&"));
	FYAI_TCHECK(strstr(token->body, "client_id=reg-1"));
	FYAI_TCHECK(field(token->body, "code_verifier", verifier,
			  sizeof(verifier)));
	/* PKCE: the challenge is the digest of the verifier. */
	FYAI_TCHECK(EVP_Digest(verifier, strlen(verifier), digest, &len,
			       EVP_sha256(), NULL));
	expect = fyai_base64url_encode(digest, len);
	FYAI_TCHECK(expect && !strcmp(expect, challenge));
	free(expect);

	/* The browser is answered when the tokens are saved. */
	MT_WAIT(t, t->redirect_status == 200);
	FYAI_TCHECK(mt_record(t, RECORD));
	FYAI_TCHECK(strstr(mt_record(t, RECORD), "token-1"));
	FYAI_TCHECK(strstr(mt_record(t, RECORD), "refresh-1"));
	FYAI_TCHECK(!strcmp(auth_state(t), "authenticated"));
	FYAI_TCHECK(fy_is_valid(fy_get(mt_status(t, "web"), "expires",
				       fy_invalid)));
	calls(t);
	mt_free(t);
	return 0;
}

int mcp_authz_code_client(void)
{
	struct oauth_route o = { 0 };
	struct mt *t = prepare(&o,
		"{type: oauth, allow_browser: true, dpop: false, "
		"scopes: [read, write], "
		"authorization_params: {access_type: offline, "
		"prompt: consent}, "
		"client: {id: me, secret: {type: env, value: SECRET}, "
		"redirect_uri: \"http://localhost/cb\"}}", NULL);
	const struct mt_seen *token;
	char v[256];

	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	FYAI_TCHECK(!mt_targets(t, "/register"));
	FYAI_TCHECK(mt_auth_param(t, "redirect_uri", v, sizeof(v)));
	FYAI_TCHECK(strstr(v, "http://localhost:") == v && strstr(v, "/cb"));
	FYAI_TCHECK(mt_auth_param(t, "scope", v, sizeof(v)) &&
		    !strcmp(v, "read write"));
	FYAI_TCHECK(mt_auth_param(t, "access_type", v, sizeof(v)) &&
		    !strcmp(v, "offline"));
	FYAI_TCHECK(mt_auth_param(t, "prompt", v, sizeof(v)) &&
		    !strcmp(v, "consent"));
	/* With a secret and no method, the metadata decides: post. */
	token = mt_target(t, "/token", 0);
	FYAI_TCHECK(strstr(token->body, "client_secret=hush"));
	/* A configured client keeps its secret out of the record. */
	FYAI_TCHECK(!strstr(mt_record(t, RECORD), "hush"));
	calls(t);
	mt_free(t);
	return 0;
}

/* The ways a client proves who it is at the token endpoint. */
int mcp_authz_code_methods(void)
{
	const struct {
		const char *extra;	/* of the client */
		const char *metadata;
		const char *expect;	/* in the token request */
		bool basic, secret_in_body;
	} cases[] = {
		{ "secret: {type: env, value: SECRET}",
		  ",\"token_endpoint_auth_methods_supported\":"
		  "[\"client_secret_basic\"]", NULL, true, false },
		{ "secret: {type: env, value: SECRET}, "
		  "token_endpoint_auth_method: client_secret_basic", NULL,
		  NULL, true, false },
		{ "secret: {type: env, value: SECRET}, "
		  "token_endpoint_auth_method: client_secret_post", NULL,
		  NULL, false, true },
		{ "secret: {type: env, value: SECRET}, "
		  "token_endpoint_auth_method: none", NULL, NULL, false,
		  false },
		{ "private_key: {type: env, value: KEY}", NULL,
		  "client_assertion=", false, false },
		{ "public: true", NULL, NULL, false, false },
	};
	struct oauth_route o;
	char auth[512];
	const struct mt_seen *token;
	struct mt *t;
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		memset(&o, 0, sizeof(o));
		o.as_extra = cases[i].metadata;
		snprintf(auth, sizeof(auth), "{type: oauth, dpop: false, "
			 "allow_browser: true, client: {id: me, "
			 "redirect_uri: \"http://127.0.0.1/cb\", %s}}",
			 cases[i].extra);
		t = prepare(&o, auth, NULL);
		t->key = fyai_jose_key_new();
		FYAI_TCHECK(t->key && !mt_connect(t));
		ready(t);
		token = mt_target(t, "/token", 0);
		FYAI_TCHECK(token);
		FYAI_TCHECK(cases[i].basic ==
			    (strstr(token->headers, "Authorization: Basic ") !=
			     NULL));
		FYAI_TCHECK(cases[i].secret_in_body ==
			    (strstr(token->body, "client_secret=hush") !=
			     NULL));
		if (cases[i].expect)
			FYAI_TCHECK(strstr(token->body, cases[i].expect));
		mt_free(t);
	}
	return 0;
}

/* A server that reads client documents needs no registration. */
int mcp_authz_metadata_document(void)
{
	struct oauth_route o = {
		.as_extra = ",\"client_id_metadata_document_supported\":true",
	};
	struct mt *t = connected(&o, "{type: oauth, allow_browser: true, "
		"client_metadata_url: \"https://fyai.example/client.json\"}");
	char v[256];

	ready(t);
	FYAI_TCHECK(!mt_targets(t, "/register"));
	FYAI_TCHECK(mt_auth_param(t, "client_id", v, sizeof(v)));
	FYAI_TCHECK(!strcmp(v, "https://fyai.example/client.json"));
	mt_free(t);
	return 0;
}

/* ---- what can go wrong ------------------------------------------------------ */

int mcp_authz_discovery_failures(void)
{
	const struct {
		struct oauth_route o;
		const char *auth;
		const char *why;
	} cases[] = {
		{ { 0 }, "{type: oauth}", "allow_browser=true" },
		{ { .no_s256 = true }, CODE_AUTH, "PKCE S256" },
		{ { .issuer = "http://other.example" }, CODE_AUTH,
		  "issuer of the metadata" },
		{ { .resource = "http://other.example/" }, CODE_AUTH,
		  "is not this server" },
		{ { .resource_doc = "{\"authorization_servers\":"
		    "[\"http://a.example\"]}" }, CODE_AUTH,
		  "no resource identifier" },
		{ { .resource_doc = "{\"resource\":\"x\"}" }, CODE_AUTH,
		  "no authorization server" },
		{ { .resource_doc = "not json" }, CODE_AUTH,
		  "not a JSON object" },
		{ { .resource_status = 500 }, CODE_AUTH, "HTTP 500" },
		{ { .as_status = 500 }, CODE_AUTH, "HTTP 500" },
		{ { .as_doc = "[1]" }, CODE_AUTH, "not a JSON object" },
		{ { .register_doc = "{}" }, CODE_AUTH, "no client_id" },
		{ { .register_status = 400 }, CODE_AUTH, "HTTP 400" },
		{ { .token_doc = "{}" }, CODE_AUTH, "no access_token" },
		{ { .token_status = 400 }, CODE_AUTH, "HTTP 400" },
		{ { .token_status = 400 }, CC_AUTH, "HTTP 400" },
	};
	struct oauth_route o;
	struct mt *t;
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		o = cases[i].o;
		t = connected(&o, cases[i].auth);
		failed(t, cases[i].why);
		FYAI_TCHECK(!strcmp(auth_state(t), "logged-out"));
		mt_free(t);
	}
	return 0;
}

/* Metadata that lacks what a login needs. */
static void bad_metadata(const char *fmt, const char *why)
{
	struct oauth_route o = { 0 };
	struct mt *t = prepare(&o, CODE_AUTH, NULL);
	char doc[1024];

	snprintf(doc, sizeof(doc), fmt, t->web.bound);
	o.as_doc = doc;
	FYAI_TCHECK(!mt_connect(t));
	failed(t, why);
	mt_free(t);
}

int mcp_authz_redirect_failures(void)
{
	const struct {
		const char *query;
		const char *as_extra;
		const char *why;
	} cases[] = {
		{ "error=access_denied", NULL, "was not completed" },
		{ "code=abc&iss=http%3A%2F%2Fevil.example", NULL,
		  "from another issuer" },
		{ "code=abc",
		  ",\"authorization_response_iss_parameter_supported\":true",
		  "has no iss" },
	};
	struct oauth_route o;
	struct mt *t;
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		memset(&o, 0, sizeof(o));
		o.as_extra = cases[i].as_extra;
		t = prepare(&o, CODE_AUTH, NULL);
		t->redirect_query = cases[i].query;
		FYAI_TCHECK(!mt_connect(t));
		failed(t, cases[i].why);
		FYAI_TCHECK(!mt_targets(t, "/token"));
		mt_free(t);
	}

	bad_metadata("{\"issuer\":\"http://%s\","
		     "\"code_challenge_methods_supported\":[\"S256\"]}",
		     "lacks required endpoints");
	bad_metadata("{\"issuer\":\"http://%1$s\","
		     "\"authorization_endpoint\":\"http://%1$s/authorize\","
		     "\"token_endpoint\":\"http://%1$s/token\","
		     "\"code_challenge_methods_supported\":[\"S256\"]}",
		     "does not support registration");
	/* Plain HTTP to another host would show what is sent. */
	bad_metadata("{\"issuer\":\"http://%1$s\","
		     "\"authorization_endpoint\":\"http://as.example/authorize\","
		     "\"token_endpoint\":\"http://%1$s/token\","
		     "\"code_challenge_methods_supported\":[\"S256\"]}",
		     "authorization endpoint is not an https address");
	bad_metadata("{\"issuer\":\"http://%1$s\","
		     "\"authorization_endpoint\":\"http://%1$s/authorize\","
		     "\"token_endpoint\":\"http://%1$s/token\","
		     "\"registration_endpoint\":\"http://as.example/register\","
		     "\"code_challenge_methods_supported\":[\"S256\"]}",
		     "registration endpoint is not an https address");
	bad_metadata("{\"issuer\":\"http://%1$s\","
		     "\"authorization_endpoint\":\"http://%1$s/authorize\","
		     "\"token_endpoint\":\"http://as.example/token\","
		     "\"code_challenge_methods_supported\":[\"S256\"]}",
		     "token endpoint is not an https address");
	return 0;
}

/* Where the metadata is when the server does not name it. */
int mcp_authz_fallbacks(void)
{
	struct oauth_route o = { .resource_status = 404 };
	struct mt *t = prepare(&o, CODE_AUTH, NULL);
	const struct mt_seen *s;

	/* No challenge names the metadata, and the server has none. */
	snprintf(o.challenge_extra, sizeof(o.challenge_extra), "x=1, ");
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(mt_targets(t, "oauth-protected-resource") >= 1);
	mt_free(t);

	/* A login asks the well-known address of the endpoint with a path. */
	memset(&o, 0, sizeof(o));
	t = mt_new();
	mt_serve(t);
	t->route = oauth_serve;
	t->route_data = &o;
	t->auto_redirect = true;
	t->servers = mt_yaml(t, "{web: {endpoint: \"$URLmcp\", "
			     "auth: " CODE_AUTH "}}");
	FYAI_TCHECK(!mt_connect(t));
	s = mt_target(t, "oauth-protected-resource", 0);
	FYAI_TCHECK(s);
	mt_free(t);
	return 0;
}

/* ---- the store -------------------------------------------------------------- */

/* A record of the server of @t, with the given members. */
static void store(struct mt *t, const char *client, const char *members)
{
	char json[1024];

	snprintf(json, sizeof(json), "{\"server\":\"web\","
		 "\"issuer\":\"http://%s\",\"resource\":\"%s\","
		 "\"client_id\":\"%s\",\"auth_method\":\"none\",%s}",
		 t->web.bound, t->web.url, client, members);
	mt_record_set(t, RECORD, json);
}

int mcp_authz_stored(void)
{
	struct oauth_route o = { .generation = 9 };
	struct mt *t = prepare(&o, CODE_AUTH, NULL);
	char v[64];
	char json[512];

	/* A token that still holds is used; nothing is asked. */
	store(t, "kept", "\"access_token\":\"token-9\",\"expires_at\":0");
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	FYAI_TCHECK(!t->auth_urls && !mt_targets(t, "/token"));
	calls(t);
	mt_free(t);

	/* The record of another issuer or resource is ignored. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	mt_record_set(t, RECORD, "{\"issuer\":\"http://other\","
		      "\"access_token\":\"token-9\"}");
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	FYAI_TCHECK(t->auth_urls == 1);
	mt_free(t);

	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	snprintf(o.challenge_extra, sizeof(o.challenge_extra), "a=b, ");
	{
		snprintf(json, sizeof(json), "{\"issuer\":\"http://%s\","
			 "\"resource\":\"http://elsewhere\","
			 "\"access_token\":\"token-9\"}", t->web.bound);
		mt_record_set(t, RECORD, json);
	}
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	FYAI_TCHECK(t->auth_urls == 1);
	mt_free(t);

	/* That of another configured client too. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, CC_AUTH, NULL);
	store(t, "not-me", "\"access_token\":\"token-9\"");
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	FYAI_TCHECK(mt_targets(t, "/token") == 1);
	FYAI_TCHECK(field(mt_target(t, "/token", 0)->body, "client_id", v,
			  sizeof(v)) && !strcmp(v, "me"));
	mt_free(t);

	/* A record that is not an object fails the discovery. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	mt_record_set(t, RECORD, "[1]");
	FYAI_TCHECK(!mt_connect(t));
	failed(t, "could not load stored OAuth credentials");
	mt_free(t);
	return 0;
}

#define EXPIRED \
	"\"access_token\":\"old\",\"refresh_token\":\"rt-old\"," \
	"\"expires_at\":1000"

/* An expired token is renewed by the host before the server is asked. */
int mcp_authz_refresh_start(void)
{
	struct oauth_route o = { .generation = 5 };
	struct mt *t = prepare(&o, CODE_AUTH, NULL);
	const char *const why[] = { "nope", NULL };
	size_t i;

	store(t, "kept", EXPIRED);
	mt_client(t);
	FYAI_TCHECK(!fyai_mcp_start(&t->mcp));
	MT_WAIT(t, t->refresh.handle);
	FYAI_TCHECK(!strcmp(t->refresh.server, "web"));
	FYAI_TCHECK(!strcmp(t->refresh.client_id, "kept"));
	FYAI_TCHECK(!strcmp(t->refresh.refresh_token, "rt-old"));
	FYAI_TCHECK(!strcmp(t->refresh.access_token, "old"));
	FYAI_TCHECK(strstr(t->refresh.token_endpoint, "/token"));
	FYAI_TCHECK(t->refresh.auth == FYAI_MCP_CLIENT_NONE);
	FYAI_TCHECK(!t->refresh.has_client_key && !t->refresh.dpop_token);
	FYAI_TCHECK(!strcmp(auth_state(t), "authorizing"));
	mt_refresh_answer(t, FYAI_MCP_OAUTH_REFRESHED, "token-5", "rt-new",
			  time(NULL) + 3600, NULL);
	MT_WAIT(t, fyai_mcp_settled(&t->mcp));
	ready(t);
	FYAI_TCHECK(t->refresh.destroys == 0);
	FYAI_TCHECK(!mt_targets(t, "/token") && !t->auth_urls);
	fyai_mcp_publish_tools(&t->mcp);
	calls(t);
	mt_free(t);

	/* A refresh that fails leaves the server down. */
	for (i = 0; i < 2; i++) {
		memset(&o, 0, sizeof(o));
		t = prepare(&o, CODE_AUTH, NULL);
		store(t, "kept", EXPIRED);
		mt_client(t);
		FYAI_TCHECK(!fyai_mcp_start(&t->mcp));
		MT_WAIT(t, t->refresh.handle);
		mt_refresh_answer(t, FYAI_MCP_OAUTH_FAILED, NULL, NULL, 0,
				  why[i]);
		MT_WAIT(t, fyai_mcp_settled(&t->mcp));
		failed(t, why[i] ? "OAuth refresh: nope" :
				   "OAuth refresh: failed");
		mt_free(t);
	}

	/* A client that goes away cancels the refresh. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	store(t, "kept", EXPIRED);
	mt_client(t);
	FYAI_TCHECK(!fyai_mcp_start(&t->mcp));
	MT_WAIT(t, t->refresh.handle);
	fyai_mcp_cleanup(&t->mcp);
	t->refresh.handle = NULL;	/* destroyed by the client */
	mt_free(t);
	return 0;
}

/* A token that expires is renewed while the server is up. */
int mcp_authz_refresh_timer(void)
{
	struct oauth_route o = { .expires_in = "200" };
	struct mt *t = connected(&o, CC_AUTH);

	ready(t);
	MT_WAIT(t, t->refresh.handle);
	FYAI_TCHECK(!strcmp(t->refresh.client_id, "me"));
	FYAI_TCHECK(!strcmp(t->refresh.client_secret, "hush"));
	FYAI_TCHECK(!*t->refresh.store_secret);
	FYAI_TCHECK(t->refresh.auth == FYAI_MCP_CLIENT_POST);
	/* A failure leaves the server up and tries again later. */
	mt_refresh_answer(t, FYAI_MCP_OAUTH_FAILED, NULL, NULL, 0, "later");
	ready(t);
	FYAI_TCHECK(strstr(mt_error_text(t, "web"), "OAuth refresh: later"));
	mt_free(t);

	/* A new token is used from then on. */
	memset(&o, 0, sizeof(o));
	o.expires_in = "200";
	t = connected(&o, CC_AUTH);
	MT_WAIT(t, t->refresh.handle);
	o.generation = 7;
	mt_refresh_answer(t, FYAI_MCP_OAUTH_ADOPTED, "token-7", "",
			  time(NULL) + 3600, NULL);
	ready(t);
	calls(t);
	FYAI_TCHECK(mt_count(t, "tools/call") == 1);
	mt_free(t);
	return 0;
}

/* ---- a call that is refused ------------------------------------------------- */

int mcp_authz_refused_call(void)
{
	struct oauth_route o = { .refresh_token = "" };
	struct mt *t = connected(&o, CC_AUTH);
	const char *out;
	bool ok = false;
	struct fyai_mcp_call_request *request;

	/* The server forgets the token: a new one, and the call goes again. */
	ready(t);
	o.generation = 99;
	o.issued = 99;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	FYAI_TCHECK(mt_count(t, "tools/call") == 2);
	mt_free(t);

	/* With a refresh token, the host renews it. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, CODE_AUTH);
	ready(t);
	o.generation = 50;
	{
		request = mt_submit(t, "mcp__web__echo", NULL);
		MT_WAIT(t, t->refresh.handle);
		FYAI_TCHECK(!strcmp(t->refresh.refresh_token, "refresh-1"));
		mt_refresh_answer(t, FYAI_MCP_OAUTH_REFRESHED, "token-50",
				  NULL, time(NULL) + 3600, NULL);
		out = mt_finish(t, request, &ok);
		FYAI_TCHECK(ok && strstr(out, "done"));
	}
	mt_free(t);

	/* A refresh that fails takes the server down and fails the call. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, CODE_AUTH);
	o.generation = 50;
	{
		request = mt_submit(t, "mcp__web__echo", NULL);
		MT_WAIT(t, t->refresh.handle);
		mt_refresh_answer(t, FYAI_MCP_OAUTH_FAILED, NULL, NULL, 0,
				  "gone");
		out = mt_finish(t, request, &ok);
		FYAI_TCHECK(!ok && strstr(out, "unavailable"));
		failed(t, "OAuth refresh: gone");
	}
	mt_free(t);
	return 0;
}

int mcp_authz_step_up(void)
{
	struct oauth_route o = { 0 };
	struct mt *t = connected(&o, CODE_AUTH);
	const char *out;
	char v[128];
	bool ok = false;

	ready(t);
	o.forbid = 1;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(ok && strstr(out, "done"));
	/* The second authorization asks for the old and the new scopes. */
	FYAI_TCHECK(t->auth_urls == 2);
	FYAI_TCHECK(mt_auth_param(t, "scope", v, sizeof(v)));
	FYAI_TCHECK(!strcmp(v, "sa sb admin"));

	/* A server that stays strict is asked twice, no more. */
	o.forbid = 10;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok);
	FYAI_TCHECK(t->auth_urls == 4);
	mt_free(t);

	/* Without a browser the user is told what to do. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, CC_AUTH);
	o.forbid = 1;
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "needs scope sb admin: run "
				       "/mcp login web"));
	FYAI_TCHECK(t->auth_urls == 0);
	mt_free(t);
	return 0;
}

/* ---- login and logout ------------------------------------------------------- */

int mcp_authz_login_logout(void)
{
	struct oauth_route o = { 0 };
	struct mt *t = connected(&o, CODE_AUTH);
	struct mt *plain;
	const char *out;
	bool ok = true;

	ready(t);
	FYAI_TCHECK(fyai_mcp_logout(&t->mcp, "nobody"));
	FYAI_TCHECK(fyai_mcp_login(&t->mcp, "nobody"));
	t->delete_rc = -2;
	FYAI_TCHECK(fyai_mcp_logout(&t->mcp, "web"));
	t->delete_rc = -1;
	FYAI_TCHECK(fyai_mcp_logout(&t->mcp, "web"));
	FYAI_TCHECK(mt_record(t, RECORD));
	t->delete_rc = 0;

	FYAI_TCHECK(!fyai_mcp_logout(&t->mcp, "web"));
	FYAI_TCHECK(!mt_record(t, RECORD));
	FYAI_TCHECK(!strcmp(auth_state(t), "logged-out"));

	/* A login registers again and authorizes. */
	FYAI_TCHECK(!fyai_mcp_login(&t->mcp, "web"));
	MT_WAIT(t, fyai_mcp_settled(&t->mcp));
	MT_WAIT(t, !strcmp(auth_state(t), "authenticated"));
	ready(t);
	FYAI_TCHECK(t->auth_urls == 2);
	FYAI_TCHECK(mt_targets(t, "/register") == 2);
	FYAI_TCHECK(mt_record(t, RECORD));
	calls(t);

	/* A login asks again although the token holds. */
	FYAI_TCHECK(!fyai_mcp_login(&t->mcp, "web"));
	MT_WAIT(t, fyai_mcp_settled(&t->mcp));
	FYAI_TCHECK(t->auth_urls == 3);

	/* A login that fails leaves the server down. */
	t->redirect_query = "error=access_denied";
	FYAI_TCHECK(!fyai_mcp_login(&t->mcp, "web"));
	MT_WAIT(t, fyai_mcp_settled(&t->mcp));
	failed(t, "was not completed");
	out = mt_call(t, "mcp__web__echo", NULL, &ok);
	FYAI_TCHECK(!ok && strstr(out, "unavailable"));
	mt_free(t);

	/* What cannot log in. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, CC_AUTH);
	FYAI_TCHECK(fyai_mcp_login(&t->mcp, "web"));
	mt_free(t);
	plain = mt_new();
	mt_serve(plain);
	plain->servers = mt_yaml(plain, "{web: {endpoint: \"$URL\"}}");
	FYAI_TCHECK(!mt_connect(plain));
	FYAI_TCHECK(fyai_mcp_login(&plain->mcp, "web"));
	FYAI_TCHECK(fyai_mcp_logout(&plain->mcp, "web"));
	mt_free(plain);
	return 0;
}

/* A login or a logout takes the place of what waits. */
int mcp_authz_login_supersedes(void)
{
	struct oauth_route o = { .expires_in = "200" };
	struct mt *t = connected(&o, CODE_AUTH);

	ready(t);
	MT_WAIT(t, t->refresh.handle);
	/* The refresh is aborted, and its handle destroyed. */
	FYAI_TCHECK(!fyai_mcp_logout(&t->mcp, "web"));
	t->refresh.handle = NULL;
	FYAI_TCHECK(!strcmp(mt_state(t, "web"), "failed"));

	/* A browser that never comes back does not hold the server. */
	t->auto_redirect = false;
	o.expires_in = NULL;
	FYAI_TCHECK(!fyai_mcp_login(&t->mcp, "web"));
	MT_WAIT(t, t->auth_urls == 2);
	FYAI_TCHECK(!strcmp(auth_state(t), "authorizing"));
	t->auto_redirect = true;
	FYAI_TCHECK(!fyai_mcp_login(&t->mcp, "web"));
	MT_WAIT(t, fyai_mcp_settled(&t->mcp));
	ready(t);
	mt_free(t);

	/* While the server starts, neither is taken. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	t->auto_redirect = false;
	mt_client(t);
	FYAI_TCHECK(!fyai_mcp_start(&t->mcp));
	MT_WAIT(t, t->auth_urls == 1);
	FYAI_TCHECK(fyai_mcp_login(&t->mcp, "web"));
	FYAI_TCHECK(fyai_mcp_logout(&t->mcp, "web"));
	/* Teardown ends the wait for the browser. */
	mt_free(t);
	return 0;
}

/* ---- the grants without a browser ------------------------------------------ */

int mcp_authz_grants(void)
{
	struct oauth_route o = { 0 };
	struct mt *t;
	const struct mt_seen *s;
	char idp[512];

	/* A secret, with the scopes of the configuration. */
	t = prepare(&o, "{type: oauth, grant: client_credentials, dpop: false, "
		    "scopes: [a, b], client: {id: me, "
		    "secret: {type: env, value: SECRET}, "
		    "token_endpoint_auth_method: client_secret_basic}}", NULL);
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	s = mt_target(t, "/token", 0);
	FYAI_TCHECK(strstr(s->body, "grant_type=client_credentials"));
	FYAI_TCHECK(strstr(s->body, "scope=a%20b"));
	FYAI_TCHECK(!strstr(s->body, "client_secret"));
	FYAI_TCHECK(strstr(s->headers, "Authorization: Basic "));
	calls(t);
	mt_free(t);

	/* A public client. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, "{type: oauth, grant: client_credentials, "
		    "client: {id: me}}");
	ready(t);
	FYAI_TCHECK(strstr(mt_target(t, "/token", 0)->body, "client_id=me"));
	mt_free(t);

	/* The identity of a workload. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, "{type: oauth, grant: jwt_bearer, client: {id: me}, "
		    "assertion: {type: env, value: ASSERT}}");
	ready(t);
	s = mt_target(t, "/token", 0);
	FYAI_TCHECK(strstr(s->body, "grant_type=urn%3Aietf%3Aparams%3Aoauth"
				    "%3Agrant-type%3Ajwt-bearer"));
	FYAI_TCHECK(strstr(s->body, "assertion=workload-assertion"));
	mt_free(t);

	memset(&o, 0, sizeof(o));
	t = connected(&o, "{type: oauth, grant: jwt_bearer, client: {id: me}, "
		    "assertion: {type: env, value: NONE}}");
	failed(t, "could not start OAuth authorization");
	mt_free(t);

	/* An enterprise: the ID token for an assertion, then the grant. */
	memset(&o, 0, sizeof(o));
	t = prepare(&o, "{type: oauth}", NULL);
	snprintf(idp, sizeof(idp), "{web: {endpoint: \"$URL\", auth: "
		 "{type: oauth, grant: enterprise, client: {id: me}, idp: "
		 "{token_endpoint: \"$URLidp\", client_id: corp, "
		 "client_secret: {type: env, value: IDPSECRET}, "
		 "id_token: {type: env, value: IDTOKEN}}}}}");
	t->servers = mt_yaml(t, idp);
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	s = mt_target(t, "/idp", 0);
	FYAI_TCHECK(s && strstr(s->body, "token-exchange"));
	FYAI_TCHECK(strstr(s->body, "subject_token=id-token-1"));
	FYAI_TCHECK(strstr(s->body, "client_id=corp"));
	FYAI_TCHECK(strstr(s->body, "client_secret=idp-secret"));
	FYAI_TCHECK(strstr(mt_target(t, "/token", 0)->body,
			   "assertion=id-jag-1"));
	calls(t);
	mt_free(t);

	/* An exchange that gives nothing. */
	memset(&o, 0, sizeof(o));
	o.exchange_doc = "{}";
	t = prepare(&o, "{type: oauth}", NULL);
	t->servers = mt_yaml(t, idp);
	FYAI_TCHECK(!mt_connect(t));
	failed(t, "the token exchange gave no assertion");
	mt_free(t);

	/* An ID token that cannot be read. */
	memset(&o, 0, sizeof(o));
	t = connected(&o, "{type: oauth, grant: enterprise, client: {id: me}, "
		    "idp: {token_endpoint: \"http://127.0.0.1:1/idp\", "
		    "client_id: corp, id_token: {type: env, value: NONE}}}");
	failed(t, "could not start OAuth authorization");
	mt_free(t);
	return 0;
}

/* ---- tokens that are bound to a key ----------------------------------------- */

#define DPOP_META ",\"dpop_signing_alg_values_supported\":[\"RS256\",\"ES256\"]"

int mcp_authz_dpop(void)
{
	struct oauth_route o = {
		.as_extra = DPOP_META, .token_type = "DPoP",
		.dpop_nonce_token = true,
	};
	char *from;
	struct mt *t = connected(&o, "{type: oauth, grant: client_credentials, "
			       "client: {id: me}}");
	const struct mt_seen *s;
	char record[2048];

	ready(t);
	/* The token request is sent again with the nonce. */
	FYAI_TCHECK(mt_targets(t, "/token") == 2);
	FYAI_TCHECK(strstr(mt_target(t, "/token", 1)->headers, "DPoP: "));
	s = mt_nth(t, "tools/list", 0);
	FYAI_TCHECK(strstr(s->headers, "Authorization: DPoP token-1"));
	FYAI_TCHECK(strstr(s->headers, "DPoP: "));
	o.dpop_nonce_server = true;
	calls(t);
	FYAI_TCHECK(mt_count(t, "tools/call") == 2);
	FYAI_TCHECK(strstr(mt_record(t, RECORD), "PRIVATE KEY"));
	FYAI_TCHECK(strstr(mt_record(t, RECORD), "DPoP"));
	snprintf(record, sizeof(record), "%s", mt_record(t, RECORD));
	mt_free(t);

	/* The record gives the token and its key back. */
	memset(&o, 0, sizeof(o));
	o.as_extra = DPOP_META;
	o.token_type = "DPoP";
	o.generation = 1;
	t = prepare(&o, "{type: oauth, grant: client_credentials, "
		    "client: {id: me}}", NULL);
	{
		/*
		 * The server of this test has another address: keep the
		 * members from the token type on, without the last brace.
		 */
		from = strstr(record, "\"token_type\"");
		FYAI_TCHECK(from);
		FYAI_TCHECK(strstr(from, "\"dpop_key\""));
		record[strlen(record) - 1] = '\0';
		store(t, "me", from);
	}
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(!mt_targets(t, "/token"));
	ready(t);
	mt_free(t);

	/* A bound token without its key is of no use. */
	memset(&o, 0, sizeof(o));
	o.as_extra = DPOP_META;
	o.token_type = "DPoP";
	t = prepare(&o, "{type: oauth, grant: client_credentials, "
		    "client: {id: me}}", NULL);
	store(t, "me", "\"token_type\":\"DPoP\",\"access_token\":\"token-1\","
	      "\"expires_at\":0");
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(mt_targets(t, "/token") == 1);
	ready(t);
	mt_free(t);

	/* `dpop: false` sends no proof. */
	memset(&o, 0, sizeof(o));
	o.as_extra = DPOP_META;
	t = connected(&o, CC_AUTH);
	ready(t);
	FYAI_TCHECK(!strstr(mt_target(t, "/token", 0)->headers, "DPoP"));
	mt_free(t);
	return 0;
}

/* A store that another process holds is tried again. */
int mcp_authz_store_busy(void)
{
	struct oauth_route o = { 0 };
	struct mt *t = prepare(&o, CODE_AUTH, NULL);

	t->save_busy = 3;
	FYAI_TCHECK(!mt_connect(t));
	ready(t);
	/* The registration took four tries, the token one. */
	FYAI_TCHECK(t->saves == 5);
	FYAI_TCHECK(mt_record(t, RECORD));
	mt_free(t);

	memset(&o, 0, sizeof(o));
	t = prepare(&o, CODE_AUTH, NULL);
	t->save_fail = 1;
	FYAI_TCHECK(!mt_connect(t));
	failed(t, "could not save registered client");
	mt_free(t);

	memset(&o, 0, sizeof(o));
	t = prepare(&o, CC_AUTH, NULL);
	t->save_fail = 1;
	FYAI_TCHECK(!mt_connect(t));
	failed(t, "could not save OAuth tokens");
	mt_free(t);
	return 0;
}

/* ---- the settings ------------------------------------------------------------ */

int mcp_authz_configuration(void)
{
#define CLIENT(extra) "{type: oauth, client: {id: me, " extra "}}"
	const char *const bad[] = {
		"5",
		"{type: magic}",
		"{type: oauth, client_metadata_url: \"http://x/y\"}",
		"{type: oauth, grant: nonsense}",
		"{type: oauth, grant: jwt_bearer}",
		"{type: oauth, grant: enterprise}",
		/* The ID token does not go over plain HTTP. */
		"{type: oauth, grant: enterprise, client: {id: me}, idp: "
			"{token_endpoint: \"http://idp.example/token\", "
			"client_id: corp, id_token: {type: env, value: IDTOKEN}}}",
		"{type: oauth, grant: client_credentials}",
		"{type: oauth, client: 5}",
		"{type: oauth, client: {redirect_uri: \"http://localhost/\"}}",
		"{type: oauth, client: {id: me}}",
		CLIENT("redirect_uri: \"http://example.com/cb\""),
		CLIENT("redirect_uri: \"https://localhost/cb\""),
		CLIENT("redirect_uri: \"not a url\""),
		CLIENT("redirect_uri: \"http://localhost/\", "
		       "secret: {type: env, value: NONE}"),
		CLIENT("redirect_uri: \"http://localhost/\", "
		       "private_key: {type: env, value: BADKEY}"),
		CLIENT("redirect_uri: \"http://localhost/\", "
		       "token_endpoint_auth_method: carrier_pigeon"),
		CLIENT("redirect_uri: \"http://localhost/\", "
		       "token_endpoint_auth_method: client_secret_post"),
		"{type: oauth, scopes: [], client: {id: me, "
			"redirect_uri: \"http://localhost/\"}}",
		"{type: oauth, scopes: [\"\"], client: {id: me, "
			"redirect_uri: \"http://localhost/\"}}",
	};
	struct mt *t;
	char yaml[512];
	size_t i;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		t = mt_new();
		mt_serve(t);
		snprintf(yaml, sizeof(yaml),
			 "{web: {endpoint: \"$URL\", auth: %s}}", bad[i]);
		t->servers = mt_yaml(t, yaml);
		FYAI_TCHECK(!mt_connect(t));
		FYAI_TCHECK(!fyai_mcp_has_server(&t->mcp, "web"));
		FYAI_TCHECK(!t->nlog);
		mt_free(t);
	}

	/* A server over stdio cannot use OAuth. */
	t = mt_new();
	t->servers = fy_mapping(t->gb, "s", fy_mapping(t->gb,
			"command", "/bin/true",
			"auth", fy_mapping(t->gb, "type", "oauth")));
	FYAI_TCHECK(!mt_connect(t));
	FYAI_TCHECK(!fyai_mcp_has_server(&t->mcp, "s"));
	mt_free(t);
	return 0;
}

/* The token of a server without OAuth. */
int mcp_authz_bearer(void)
{
	const struct {
		const char *entry;
		const char *header;	/* NULL: no server */
	} cases[] = {
		{ "auth_token: {type: env, value: TOKEN_VAR}",
		  "Authorization: Bearer envtok" },
		{ "auth: {type: bearer}", "Authorization: Bearer of-options" },
		{ "timeout: 3", "Authorization: Bearer of-options" },
		{ "auth_token: {type: auto}", "" },
		{ "auth_token: {type: env, value: MISSING}", NULL },
		{ "auth_token: {type: env, value: \"\"}", NULL },
		{ "auth_token: {type: file, value: x}", NULL },
		{ "auth_token: hello", NULL },
	};
	struct mt *t;
	char yaml[512];
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		t = mt_new();
		mt_serve(t);
		t->auth_token = "of-options";
		snprintf(yaml, sizeof(yaml), "{web: {endpoint: \"$URL\", %s}}",
			 cases[i].entry);
		t->servers = mt_yaml(t, yaml);
		FYAI_TCHECK(!mt_connect(t));
		if (!cases[i].header) {
			FYAI_TCHECK(!fyai_mcp_has_server(&t->mcp, "web"));
		} else if (*cases[i].header) {
			FYAI_TCHECK(mt_header(mt_nth(t, "tools/list", 0),
					      cases[i].header));
			FYAI_TCHECK(!strcmp(auth_state(t), "bearer"));
		} else {
			FYAI_TCHECK(!strstr(mt_nth(t, "tools/list", 0)->headers,
					    "Authorization"));
			FYAI_TCHECK(!strcmp(auth_state(t), "none"));
		}
		mt_free(t);
	}
	return 0;
}

/* The fields of a form, and the assertion of a client with a key. */
int mcp_authz_grant_forms(void)
{
	struct fyai_buf body = { 0 };
	EVP_PKEY *key = NULL;
	EVP_PKEY_CTX *ctx;

	FYAI_TCHECK(!fyai_mcp_form_add(&body, "a", NULL));
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "a", ""));
	FYAI_TCHECK(!body.len);
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "a", "x y&z"));
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "b", "1"));
	FYAI_TCHECK(!strcmp(body.data, "a=x%20y%26z&b=1"));

	/* A key that signs no JWS that the client knows. */
	ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
	FYAI_TCHECK(ctx && EVP_PKEY_keygen_init(ctx) == 1 &&
		    EVP_PKEY_keygen(ctx, &key) == 1);
	FYAI_TCHECK(fyai_mcp_form_assertion(&body, key, "me", "them"));
	FYAI_TCHECK(!strstr(body.data, "client_assertion"));
	EVP_PKEY_CTX_free(ctx);
	EVP_PKEY_free(key);
	fyai_buf_free(&body);
	return 0;
}
