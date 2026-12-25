/*
 * fyai_mcp_oauth.c - the token refresh of an MCP server that uses OAuth
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include "config.h"

#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include "fyai.h"
#include "fyai_auth_util.h"
#include "fyai_buf.h"
#include "fyai_cred.h"
#include "fyai_curl.h"
#include "fyai_dpop.h"
#include "fyai_event.h"
#include "fyai_jose.h"
#include "fyai_mcp_grant.h"
#include "fyai_mcp_oauth.h"
#include "fyai_secret.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

/* A token that is valid for this long more is not renewed. */
#define OAUTH_ADOPT_WINDOW 30

enum refresh_state {
	RS_WAIT_LOCK,		/* the timer tries the store lock */
	RS_PENDING,		/* the token request is out */
	RS_DONE,		/* the owner has the answer */
};

struct fyai_mcp_oauth_refresh {
	struct fyai_ctx *ctx;
	fyai_mcp_oauth_done_fn done;
	void *userdata;
	enum refresh_state state;
	struct fyai_event_source *timer;
	int lockfd;
	struct fyai_curl_transfer *transfer;
	CURL *curl;
	struct curl_slist *headers;
	struct fyai_buf response;
	char *body;
	/*
	 * The owner cancelled while the token request was out; the answer is
	 * still saved. @owner_gone: the owner destroyed the request meanwhile,
	 * so the end of the transfer frees it.
	 */
	bool detached;
	bool owner_gone;
	/* Copies of the spec. The tokens are cleared when they are freed. */
	char *server, *issuer, *resource, *endpoint, *client_id, *client_secret;
	char *store_secret, *scopes, *access_token, *refresh_token;
	enum fyai_mcp_oauth_client_auth auth;
	long timeout;
	char *client_key, *dpop_key, *dpop_nonce;
	bool dpop_token;
	bool nonce_retried;	/* use_dpop_nonce was answered once */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_mcp_oauth_refresh_ctx(const struct fyai_mcp_oauth_refresh *o)
{
	return o->ctx;
}

static void secret_free(char **p)
{
	size_t len;

	if (!*p)
		return;
	len = strlen(*p);
	fyai_secret_clear_and_free(p, &len);
}

static char *dup_or_empty(const char *s)
{
	return strdup(s ? s : "");
}

const char *fyai_mcp_oauth_client_auth_name(enum fyai_mcp_oauth_client_auth auth)
{
	switch (auth) {
	case FYAI_MCP_CLIENT_POST:
		return "client_secret_post";
	case FYAI_MCP_CLIENT_BASIC:
		return "client_secret_basic";
	case FYAI_MCP_CLIENT_KEY:
		return "private_key_jwt";
	case FYAI_MCP_CLIENT_NONE:
		break;
	}
	return "none";
}

static void refresh_free(struct fyai_mcp_oauth_refresh *r)
{
	if (r->transfer)
		fyai_curl_transfer_destroy(r->transfer);
	fyai_event_source_remove(r->timer);
	fyai_auth_store_unlock(r->lockfd);
	curl_easy_cleanup(r->curl);
	curl_slist_free_all(r->headers);
	free(r->response.data);
	if (r->body) {
		fyai_secret_clear(r->body, strlen(r->body));
		free(r->body);
	}
	free(r->server);
	free(r->issuer);
	free(r->resource);
	free(r->endpoint);
	free(r->client_id);
	secret_free(&r->client_secret);
	secret_free(&r->store_secret);
	free(r->scopes);
	secret_free(&r->access_token);
	secret_free(&r->refresh_token);
	secret_free(&r->client_key);
	secret_free(&r->dpop_key);
	free(r->dpop_nonce);
	free(r);
}

/* Give the owner the answer, once. The request may be gone on return. */
static void refresh_finish(struct fyai_mcp_oauth_refresh *r,
			   enum fyai_mcp_oauth_outcome outcome,
			   const char *access, const char *refresh,
			   time_t expires_at, const char *message)
{
	struct fyai_mcp_oauth_result res = {
		.outcome = outcome, .access_token = access,
		.refresh_token = refresh, .expires_at = expires_at,
		.message = message,
	};

	r->state = RS_DONE;
	fyai_auth_store_unlock(r->lockfd);
	r->lockfd = -1;
	if (r->detached) {
		/* The owner has its answer already. */
		if (r->owner_gone)
			refresh_free(r);
		return;
	}
	if (r->done)
		r->done(r, &res, r->userdata);
}

static void refresh_fail(struct fyai_mcp_oauth_refresh *r, const char *message)
{
	if (!r->detached)
		fyai_error(fyai_mcp_oauth_refresh_ctx(r), "MCP server '%s' OAuth refresh failed: %s",
			   r->server, message);
	refresh_finish(r, FYAI_MCP_OAUTH_FAILED, NULL, NULL, 0, message);
}

static int record_save(struct fyai_mcp_oauth_refresh *r, const char *access,
		       const char *refresh, time_t expires_at)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(fyai_mcp_oauth_refresh_ctx(r));
	const char *json, *name;
	fy_generic doc;

	if (!gb)
		return -1;
	doc = fy_mapping(gb,
		"server", r->server, "issuer", r->issuer,
		"resource", r->resource, "client_id", r->client_id,
		"client_secret", r->store_secret, "scopes", r->scopes,
		"access_token", access, "refresh_token", refresh,
		"expires_at", (long long)expires_at,
		"auth_method", fyai_mcp_oauth_client_auth_name(r->auth),
		"token_type", r->dpop_token ? "DPoP" : "Bearer",
		"dpop_key", r->dpop_key);
	json = emit_json_string(gb, doc);
	if (!json)
		return -1;
	name = fy_sprintfa("mcp-auth-%s.json", r->server);
	return fyai_auth_store_write(fyai_mcp_oauth_refresh_ctx(r), name, json);
}

static int token_submit(struct fyai_mcp_oauth_refresh *r);

static size_t token_header(char *buf, size_t size, size_t nitems, void *ud)
{
	struct fyai_mcp_oauth_refresh *r = ud;

	fyai_dpop_nonce_header(&r->dpop_nonce, buf, size * nitems);
	return size * nitems;
}

static void token_complete(struct fyai_curl_transfer *transfer, void *ud)
{
	struct fyai_mcp_oauth_refresh *r = ud;
	struct fy_generic_builder *gb;
	fy_generic doc;
	const char *access, *refresh;
	char *msg = NULL;
	CURLcode code;
	long status = 0;
	time_t expires_at;
	bool ok = false;

	code = fyai_curl_collect(transfer);
	curl_easy_getinfo(r->curl, CURLINFO_RESPONSE_CODE, &status);
	fyai_curl_transfer_destroy(transfer);
	r->transfer = NULL;
	if (code == CURLE_ABORTED_BY_CALLBACK) {
		refresh_finish(r, FYAI_MCP_OAUTH_CANCELLED, NULL, NULL, 0, NULL);
		return;
	}
	if (code == CURLE_OK && (status == 400 || status == 401) &&
	    *r->dpop_key && !r->nonce_retried && r->response.data &&
	    strstr(r->response.data, "use_dpop_nonce")) {
		/* The same request, with the nonce in its proof. */
		r->nonce_retried = true;
		curl_easy_cleanup(r->curl);
		r->curl = NULL;
		curl_slist_free_all(r->headers);
		r->headers = NULL;
		fyai_buf_free(&r->response);
		if (r->body)
			fyai_secret_clear(r->body, strlen(r->body));
		free(r->body);
		r->body = NULL;
		if (!token_submit(r))
			return;
		msg = "could not send the token request again";
		goto fail;
	}
	if (code != CURLE_OK || status < 200 || status >= 300) {
		msg = fy_sprintfa("token request failed: %s (HTTP %ld)",
				  curl_easy_strerror(code), status);
		goto fail;
	}
	gb = fyai_ctx_transient_gb(fyai_mcp_oauth_refresh_ctx(r));
	doc = gb ? parse_json_string(gb, r->response.data ?
				     r->response.data : "") : fy_invalid;
	access = "";
	if (fy_is_mapping(doc))
		access = fy_get(doc, "access_token", "");
	if (!*access) {
		msg = "token response has no access_token";
		goto fail;
	}
	/* A response with no new refresh token keeps the one that was sent. */
	refresh = fy_get(doc, "refresh_token", "");
	if (!*refresh)
		refresh = r->refresh_token;
	expires_at = time(NULL) + (time_t)fy_get(doc, "expires_in", 3600LL);
	if (record_save(r, access, refresh, expires_at)) {
		msg = "could not save the OAuth tokens";
		goto fail;
	}
	ok = true;
	refresh_finish(r, FYAI_MCP_OAUTH_REFRESHED, access, refresh, expires_at,
		       NULL);
fail:
	if (!ok)
		refresh_fail(r, msg);
}

/* Add the DPoP proof of this token request to its headers. */
static int token_proof(struct fyai_mcp_oauth_refresh *r)
{
	EVP_PKEY *key;
	char *proof = NULL;
	struct curl_slist *h;
	int rc = -1;

	if (!*r->dpop_key || !r->dpop_token)
		return 0;
	key = fyai_jose_key_load(r->dpop_key);
	if (key)
		proof = fyai_dpop_proof(key, "POST", r->endpoint, NULL,
					r->dpop_nonce);
	h = proof ? curl_slist_append(r->headers,
			fy_sprintfa("DPoP: %s", proof)) : NULL;
	if (h) {
		r->headers = h;
		rc = 0;
	}
	free(proof);
	EVP_PKEY_free(key);
	return rc;
}

static int token_submit(struct fyai_mcp_oauth_refresh *r)
{
	struct fyai_buf body = { 0 };
	EVP_PKEY *key = NULL;
	int rc = -1;

	if (fyai_mcp_form_add(&body, "grant_type", "refresh_token") ||
	    fyai_mcp_form_add(&body, "refresh_token", r->refresh_token) ||
	    fyai_mcp_form_add(&body, "client_id", r->client_id) ||
	    fyai_mcp_form_add(&body, "resource", r->resource) ||
	    (r->auth == FYAI_MCP_CLIENT_POST &&
	     fyai_mcp_form_add(&body, "client_secret", r->client_secret)))
		goto out;
	if (r->auth == FYAI_MCP_CLIENT_KEY) {
		key = r->client_key ? fyai_jose_key_load(r->client_key) : NULL;
		if (!key || fyai_mcp_form_assertion(&body, key, r->client_id,
						    r->issuer))
			goto out;
	}
	r->body = body.data;
	body.data = NULL;
	r->headers = curl_slist_append(r->headers,
		"Content-Type: application/x-www-form-urlencoded");
	r->curl = curl_easy_init();
	if (!r->body || !r->headers || !r->curl || token_proof(r))
		goto out;
	/* Reserve SIGALRM for the watchdog. */
	curl_easy_setopt(r->curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(r->curl, CURLOPT_URL, r->endpoint);
	curl_easy_setopt(r->curl, CURLOPT_WRITEFUNCTION, write_response);
	curl_easy_setopt(r->curl, CURLOPT_WRITEDATA, &r->response);
	curl_easy_setopt(r->curl, CURLOPT_HEADERFUNCTION, token_header);
	curl_easy_setopt(r->curl, CURLOPT_HEADERDATA, r);
	curl_easy_setopt(r->curl, CURLOPT_TIMEOUT, r->timeout);
	if (fyai_mcp_oauth_refresh_ctx(r)->link->user_agent)
		curl_easy_setopt(r->curl, CURLOPT_USERAGENT, fyai_mcp_oauth_refresh_ctx(r)->link->user_agent);
	if (r->auth == FYAI_MCP_CLIENT_BASIC) {
		curl_easy_setopt(r->curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
		curl_easy_setopt(r->curl, CURLOPT_USERNAME, r->client_id);
		curl_easy_setopt(r->curl, CURLOPT_PASSWORD, r->client_secret);
	}
	curl_easy_setopt(r->curl, CURLOPT_POSTFIELDS, r->body);
	curl_easy_setopt(r->curl, CURLOPT_HTTPHEADER, r->headers);
	r->transfer = fyai_curl_submit((fyai_mcp_oauth_refresh_ctx(r))->link->pump, r->curl, token_complete, r);
	rc = r->transfer ? 0 : -1;
out:
	fyai_buf_free(&body);
	EVP_PKEY_free(key);
	return rc;
}

/*
 * With the lock: read the record again. A token that differs from the one in
 * memory was renewed by another process; take it and send nothing. Else send
 * the refresh token that the store holds, which a rotation by another process
 * may have changed.
 */
static void refresh_locked(struct fyai_mcp_oauth_refresh *r)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(fyai_mcp_oauth_refresh_ctx(r));
	const char *name, *s_access, *s_refresh;
	char *text;
	fy_generic doc;
	long long s_expires;

	name = fy_sprintfa("mcp-auth-%s.json", r->server);
	text = fyai_auth_store_read(fyai_mcp_oauth_refresh_ctx(r), name);
	doc = text && gb ? parse_json_string(gb, text) : fy_invalid;
	free(text);
	if (fy_is_mapping(doc) &&
	    fy_equal(fy_get(doc, "issuer", ""), r->issuer) &&
	    fy_equal(fy_get(doc, "resource", ""), r->resource)) {
		s_access = fy_get(doc, "access_token", "");
		s_refresh = fy_get(doc, "refresh_token", "");
		s_expires = fy_get(doc, "expires_at", 0LL);
		if (*s_access && s_expires > (long long)time(NULL) +
		    OAUTH_ADOPT_WINDOW &&
		    fyai_cred_tag(s_access) != fyai_cred_tag(r->access_token)) {
			refresh_finish(r, FYAI_MCP_OAUTH_ADOPTED, s_access,
				       *s_refresh ? s_refresh : r->refresh_token,
				       (time_t)s_expires, NULL);
			return;
		}
		if (*s_refresh) {
			secret_free(&r->refresh_token);
			r->refresh_token = strdup(s_refresh);
			if (!r->refresh_token) {
				refresh_fail(r, "out of memory");
				return;
			}
		}
	}
	if (!*r->refresh_token) {
		refresh_fail(r, "the server has no refresh token");
		return;
	}
	r->state = RS_PENDING;
	if (token_submit(r))
		refresh_fail(r, "could not start the token request");
}

static enum fyai_event_action refresh_timer(const struct fyai_event *ev)
{
	struct fyai_mcp_oauth_refresh *r = ev->userdata;
	int rc;

	r->timer = NULL;
	r->lockfd = fyai_auth_store_lock(fyai_mcp_oauth_refresh_ctx(r), true);
	if (r->lockfd == -2) {
		rc = fyai_event_add_timer(ev->loop, 50, 0, refresh_timer, r,
					  &r->timer);
		if (rc)
			refresh_fail(r, "could not wait for the store");
		return FYAIEA_CONTINUE;
	}
	if (r->lockfd < 0) {
		refresh_fail(r, "could not lock the store");
		return FYAIEA_CONTINUE;
	}
	refresh_locked(r);
	return FYAIEA_CONTINUE;
}

struct fyai_mcp_oauth_refresh *
fyai_mcp_oauth_refresh_submit(struct fyai_ctx *ctx,
			      const struct fyai_mcp_oauth_spec *spec,
			      fyai_mcp_oauth_done_fn done, void *userdata)
{
	struct fyai_mcp_oauth_refresh *r;
	struct fyai_event_loop *el;
	int rc;

	r = calloc(1, sizeof(*r));
	fyai_error_check(ctx, r, err_out, "could not allocate the OAuth refresh");
	r->ctx = ctx;
	r->done = done;
	r->userdata = userdata;
	r->lockfd = -1;
	r->auth = spec->auth;
	r->timeout = spec->timeout > 0 ? spec->timeout : 30;
	r->server = dup_or_empty(spec->server);
	r->issuer = dup_or_empty(spec->issuer);
	r->resource = dup_or_empty(spec->resource);
	r->endpoint = dup_or_empty(spec->token_endpoint);
	r->client_id = dup_or_empty(spec->client_id);
	r->client_secret = dup_or_empty(spec->client_secret);
	r->store_secret = dup_or_empty(spec->store_secret);
	r->scopes = dup_or_empty(spec->scopes);
	r->access_token = dup_or_empty(spec->access_token);
	r->refresh_token = dup_or_empty(spec->refresh_token);
	r->client_key = dup_or_empty(spec->client_key);
	r->dpop_key = dup_or_empty(spec->dpop_key);
	r->dpop_nonce = dup_or_empty(spec->dpop_nonce);
	r->dpop_token = spec->dpop_token;
	fyai_error_check(ctx, r->server && r->issuer && r->resource &&
			 r->endpoint && r->client_id && r->client_secret &&
			 r->store_secret && r->scopes && r->access_token &&
			 r->refresh_token && r->client_key && r->dpop_key &&
			 r->dpop_nonce, err_free,
			 "could not copy the OAuth refresh");
	el = fyai_ctx_loop(ctx);
	fyai_error_check(ctx, el, err_free,
			 "could not acquire the application event loop");
	r->state = RS_WAIT_LOCK;
	/* The work starts from the loop, so the owner never sees it inside submit. */
	rc = fyai_event_add_timer(el, 1, 0, refresh_timer, r, &r->timer);
	fyai_error_check(ctx, !rc, err_free,
			 "could not start the OAuth refresh");
	return r;

err_free:
	refresh_free(r);
err_out:
	return NULL;
}

void fyai_mcp_oauth_refresh_cancel(struct fyai_mcp_oauth_refresh *r)
{
	if (!r || r->state == RS_DONE || r->detached)
		return;
	if (r->state == RS_PENDING) {
		/* The refresh token is on the wire: read the answer. */
		r->detached = true;
		if (r->done)
			r->done(r, &(struct fyai_mcp_oauth_result){
				.outcome = FYAI_MCP_OAUTH_CANCELLED }, r->userdata);
		return;
	}
	fyai_event_source_remove(r->timer);
	r->timer = NULL;
	refresh_finish(r, FYAI_MCP_OAUTH_CANCELLED, NULL, NULL, 0, NULL);
}

void fyai_mcp_oauth_refresh_destroy(struct fyai_mcp_oauth_refresh *r)
{
	if (!r)
		return;
	if (r->detached && r->transfer) {
		/* The end of the transfer saves the tokens and frees it. */
		r->owner_gone = true;
		return;
	}
	refresh_free(r);
}

void fyai_mcp_oauth_refresh_abort(struct fyai_mcp_oauth_refresh *r)
{
	if (r)
		refresh_free(r);
}
