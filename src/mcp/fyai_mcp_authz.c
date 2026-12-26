/*
 * fyai_mcp_authz.c - authorization of a server over HTTP
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include "fyai_mcp_priv.h"

/* The most bytes of a secret that a file holds: a key or a token. */
#define MCP_SECRET_FILE_MAX	(64 * 1024)

static void mcp_oauth_refresh_schedule(struct fyai_mcp_ctx *mcp);
static void mcp_oauth_save_then(struct mcp_oauth_discovery *od,
				void (*next)(struct mcp_oauth_discovery *),
				const char *fail);
static int mcp_oauth_token_grant(struct mcp_oauth_discovery *od,
				 const char *assertion);
static int mcp_oauth_grant_start(struct mcp_oauth_discovery *od);
static int mcp_oauth_discovery_submit(struct mcp_oauth_discovery *od);

void mcp_oauth_secret_free(char **secretp)
{
	size_t len;

	if (!secretp || !*secretp)
		return;
	len = strlen(*secretp);
	fyai_secret_clear_and_free(secretp, &len);
}

/* The keys and nonces of a server. */
void mcp_oauth_keys_free(struct fyai_mcp_ctx *mcp)
{
	EVP_PKEY_free(mcp->oauth_client_key);
	mcp->oauth_client_key = NULL;
	EVP_PKEY_free(mcp->dpop_key);
	mcp->dpop_key = NULL;
	free(mcp->dpop_as_nonce);
	free(mcp->dpop_rs_nonce);
	mcp->dpop_as_nonce = mcp->dpop_rs_nonce = NULL;
}

/*
 * The server goes away while a refresh runs: the refresh is stopped, and a
 * token request that is out finishes by itself and saves its answer.
 */
void mcp_oauth_refresh_release(struct fyai_mcp_ctx *mcp)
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

/*
 * Extract one auth-param from a WWW-Authenticate challenge. MCP metadata URLs
 * are quoted strings in practice, but accepting a token value makes the parser
 * tolerant of otherwise valid producers. Backslash quoting is decoded in the
 * returned allocation.
 */
char *mcp_auth_param(const char *challenge, const char *name)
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

const char *mcp_server_auth_token(struct fyai_mcp *mc,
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

int mcp_server_auth_mode(struct fyai_mcp *mc, fy_generic config,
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

int mcp_oauth_configure_client(struct fyai_mcp *mc,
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

void mcp_oauth_discovery_destroy(struct mcp_oauth_discovery *od)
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

/* Add the scopes of @more (space separated) to the scope hint, once each. */
static char *mcp_scope_union(const char *have, const char *more)
{
	struct fyai_buf b = { 0 };
	char *copy = strdup(more), *save = NULL, *tok;
	const char *at;
	size_t n;
	bool found;

	if (!copy)
		return NULL;
	(void)fyai_buf_append(&b, have);
	for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
		at = have;
		n = strlen(tok);
		found = false;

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
void mcp_oauth_hint_union(struct fyai_mcp_ctx *mcp, const char *more)
{
	char *u = mcp_scope_union(mcp->oauth_stepup ? mcp->oauth_stepup : "",
				  more);

	if (!u)
		return;
	free(mcp->oauth_stepup);
	mcp->oauth_stepup = u;
}

/* Keep @scope (malloc'd, may be NULL) as the scope hint of the server. */
void mcp_oauth_hint_set(struct fyai_mcp_ctx *mcp, char *scope)
{
	if (!scope)
		return;
	free(mcp->oauth_scope_hint);
	mcp->oauth_scope_hint = scope;
}

char *mcp_oauth_resource_url(const char *endpoint)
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
int mcp_oauth_bearer_set(struct fyai_mcp_ctx *mcp, const char *token)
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
	struct fyai_buf b;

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
		memset(&b, 0, sizeof(b));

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
	struct fyai_buf sb;
	fy_generic sc, sl;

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
		memset(&sb, 0, sizeof(sb));
		sl = fy_get(doc, "scopes_supported", fy_invalid);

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

int mcp_oauth_discovery_start(struct mcp_startup *su)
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
int mcp_oauth_recovery_begin(struct fyai_mcp_ctx *mcp)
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
