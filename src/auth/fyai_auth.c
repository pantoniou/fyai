/*
 * fyai_auth.c - machine-local ChatGPT subscription authentication
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_AUTH

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <openssl/rand.h>

#include "fyai_host.h"
#include "fyai_sink.h"
#include "fyai.h"
#include "fyai_event.h"
#include "fyai_oauth.h"
#include "fyai_app.h"
#include "fyai_auth.h"
#include "fyai_secret.h"
#include "fyai_secret_store.h"
#include "fyai_curl.h"
#include "fyai_auth_util.h"
#include "fyai_cred.h"
#include "fyai_transport_server.h"
#include "fyai_transport_boot.h"
#include "fyai_display.h"
#include "fyai_markdown.h"
#include "fyai_render.h"
#include "fyai_config.h"
#include "fyai_grammar.h"
#include "fyai_transient.h"

/* What the component reports into its sink. */
#define fyai_cred_error(_cred, _fmt, ...) \
	fyai_diag_type((_cred)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_cred_warning(_cred, _fmt, ...) \
	fyai_diag_type((_cred)->diag, FYAIET_WARNING, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_cred_notice(_cred, _fmt, ...) \
	fyai_diag_type((_cred)->diag, FYAIET_NOTICE, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_cred_debug(_cred, _fmt, ...) \
	fyai_diag_type((_cred)->diag, FYAIET_DEBUG, \
		       (_fmt) , ## __VA_ARGS__)

#define fyai_cred_error_check(_cred, _cond, _label, _fmt, ...) \
	fyai_diag_check((_cred)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

/* The idle loop releases the transient builder between callbacks: make it on use. */
static struct fy_generic_builder *auth_gb(struct fyai_cred *cred)
{
	return fyai_transient_get(cred->transient);
}

/* Subscription credentials are sent only to these trusted OpenAI endpoints. */
#define AUTH_ISSUER FYAI_AUTH_ISSUER
#define AUTH_AUTHORIZE_URL AUTH_ISSUER "/api/accounts/authorize"
#define AUTH_TOKEN_URL AUTH_ISSUER "/api/accounts/oauth/token"
#define AUTH_JWKS_URL AUTH_ISSUER "/.well-known/jwks.json"
#define AUTH_RESOURCE "https://api.openai.com/v1"
#define AUTH_DYNAMIC_CLIENT "dynamic_agent_client"
#define AUTH_PLAN_SCOPE "chatgpt.tokens.use.direct"
#define AUTH_SCOPES "openid profile email offline_access resource.invoke " AUTH_PLAN_SCOPE
#define AUTH_CALLBACK_PATH "/auth/callback"
#define AUTH_CALLBACK_TIMEOUT_MS 600000
#define AUTH_PORT 1455
#define AUTH_FALLBACK_PORT 1457
#define AUTH_REFRESH_WINDOW 300
/* The longest wait at exit for a token request that a cancel detached. */
#define AUTH_DRAIN_S 30

struct auth_http {
	char *data;
	size_t len;
	long status;
};

static struct fy_generic_builder *auth_builder(struct fyai_cred *cred)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
		.parent = cred->cfg->gb,
	};

	if (!cred->auth_gb)
		cred->auth_gb = fy_generic_builder_create(&cfg);
	return cred->auth_gb;
}

/* The URL of a refresh endpoint: @path under the issuer. */
static const char *auth_refresh_url(struct fyai_cred *cred, const char *path)
{
	const char *base = cred->cfg->auth_refresh_base;

	return fy_gb_intern_string(auth_builder(cred),
			fy_sprintfa("%s%s", base ? base : AUTH_ISSUER, path));
}

static int auth_save_file(struct fyai_cred *cred, struct fyai_credentials *c);
static int auth_delete_file(struct fyai_cred *cred);

static void credentials_clear(struct fyai_credentials *c)
{
	if (!c)
		return;
	memset(c, 0, sizeof(*c));
	c->registrations = fy_invalid;
}

const char *fyai_auth_mode_string(enum fyai_auth_mode mode)
{
	switch (mode) {
	case FYAI_AUTH_AUTO: return "auto";
	case FYAI_AUTH_API_KEY: return "api-key";
	case FYAI_AUTH_CHATGPT: return "chatgpt";
	}
	return "unknown";
}

static const char *auth_state_dir(struct fyai_cred *cred)
{
	struct fyai_cfg *cfg = cred->cfg;
	const char *p;
	const char *home;
	const char *dir = NULL;

	if (cfg->auth_state_dir)
		return cfg->auth_state_dir;

	dir = NULL;

	p = getenv("XDG_STATE_HOME");
	if (p && *p)
		dir = fy_gb_intern_string(auth_builder(cred), fy_sprintfa("%s/fyai", p));

	if (!dir) {
		home = getenv("HOME");
		if (home && *home)
			dir = fy_gb_intern_string(auth_builder(cred),
				fy_sprintfa("%s/.local/state/fyai", home));
	}
	if (!dir)
		dir = "";

	cfg->auth_state_dir = dir;

	return dir;
}

static const char *auth_path(struct fyai_cred *cred, const char *name, bool create)
{
	const char *dir;

	dir = auth_state_dir(cred);
	if (!dir || !*dir)
		return "";
	if (create && (fyai_mkdir_p(dir) || mkdir_private(dir)))
		return "";
	return fy_gb_intern_string(auth_gb(cred),
			fy_sprintfa("%s/%s", dir, name));
}

static int auth_lock_mode(struct fyai_cred *cred, bool nonblock)
{
	const char *path;
	int operation;
	int saved_errno;
	int fd = -1;

	path = auth_path(cred, "auth.lock", true);
	if (!*path)
		goto err_out;

	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		goto err_out;

	operation = LOCK_EX | (nonblock ? LOCK_NB : 0);
	if (flock(fd, operation)) {
		saved_errno = errno;
		close(fd);
		if (nonblock &&
		    (saved_errno == EWOULDBLOCK || saved_errno == EAGAIN))
			return -2;
		errno = saved_errno;
		fd = -1;
		goto err_out;
	}

	return fd;

err_out:
	if (fd >= 0)
		close(fd);
	return -1;
}

static int auth_lock_try(struct fyai_cred *cred)
{
	return auth_lock_mode(cred, true);
}

static void auth_unlock(struct fyai_cred *cred, int fd)
{
	(void)cred;

	if (fd < 0)
		return;

	flock(fd, LOCK_UN);
	close(fd);
}

static int auth_parse_content(struct fyai_cred *cred, struct fyai_credentials *c,
			      const char *text, size_t len, const char *storage)
{
	struct fy_generic_builder *gb;
	fy_generic doc;

	gb = auth_builder(cred);
	credentials_clear(c);
	doc = fyut_parse_json_string_size(auth_gb(cred), text, len);
	if (!fy_is_mapping(doc))
		return -1;
	c->registrations = fy_gb_internalize(gb, fy_get(doc, "registrations", fy_map_empty));
	c->client_id = fy_gb_intern_string(gb, fy_get(doc, "client_id", ""));
	c->host_id = fy_gb_intern_string(gb, fy_get(doc, "ext_agent_host_id", ""));
	c->subject = fy_gb_intern_string(gb, fy_get(doc, "subject", ""));
	c->scope = fy_gb_intern_string(gb, fy_get(doc, "scope", ""));
	c->email = fy_gb_intern_string(gb, fy_get(doc, "email", ""));
	c->access_token = fy_gb_intern_string(gb, fy_get(doc, "access_token", ""));
	c->refresh_token = fy_gb_intern_string(gb, fy_get(doc, "refresh_token", ""));
	c->id_token = fy_gb_intern_string(gb, fy_get(doc, "id_token", ""));
	c->expires_at = (time_t)fy_get(doc, "expires_at", 0LL);
	c->storage = fy_gb_intern_string(gb, storage);
	c->account_id = c->subject;
	c->plan = "ChatGPT plan";
	return 0;
}

bool fyai_auth_credentials_ready(const struct fyai_credentials *c)
{
	return !fy_str_empty(c->client_id) && strcmp(c->client_id, AUTH_DYNAMIC_CLIENT) &&
	       !fy_str_empty(c->host_id) && !fy_str_empty(c->subject) &&
	       !fy_str_empty(c->access_token) && !fy_str_empty(c->refresh_token) &&
	       !fy_str_empty(c->id_token) &&
	       fyai_auth_scope_has(c->scope, AUTH_PLAN_SCOPE) &&
	       fyai_auth_scope_has(c->scope, "resource.invoke");
}

static int auth_load_file(struct fyai_cred *cred, struct fyai_credentials *c)
{
	const char *path;
	char *text = NULL;
	struct stat st;
	int fd = -1, rc = -1;
	ssize_t n;
	size_t size, total;

	/*
	 * Not being logged in is the ordinary case - the caller falls back to
	 * an API key - so an absent store is only debug. A store that exists
	 * but cannot be used is a different matter: it leaves the user looking
	 * logged in while every request is anonymous, so say so.
	 */
	path = auth_path(cred, "auth.json", false);
	if (!*path) {
		fyai_cred_debug(cred, "no credential store path");
		goto err_out;
	}

	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		if (errno == ENOENT)
			fyai_cred_debug(cred, "no stored credentials at %s",
					path);
		else
			fyai_cred_warning(cred, "ignoring %s: %s", path,
					  strerror(errno));
		goto err_out;
	}

	if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
		fyai_cred_warning(cred, "ignoring %s: not a regular file",
				  path);
		goto err_out;
	}

	if (st.st_mode & 077) {
		fyai_cred_warning(cred,
				  "ignoring %s: group or world accessible; "
				  "run chmod 600 on it",
				  path);
		goto err_out;
	}

	if (st.st_size < 0 || st.st_size > 1024 * 1024) {
		fyai_cred_warning(cred, "ignoring %s: implausible size", path);
		goto err_out;
	}
	size = (size_t)st.st_size;

	/* read the whole file */
	text = malloc(size + 1);
	if (!text)
		goto err_out;

	for (total = 0; total < size; total += n) {
		do {
			n = read(fd, text + total, size - total);
		} while (n == -1 && (errno == EINTR || errno == EAGAIN));
		if (n <= 0) {
			fyai_cred_warning(cred, "ignoring %s: short read",
					  path);
			goto err_out;
		}
	}
	close(fd);
	fd = -1;
	text[size] = '\0';

	rc = auth_parse_content(cred, c, text, size, "file");
	free(text);
	text = NULL;

out:
	if (rc)
		credentials_clear(c);

	free(text);
	text = NULL;

	if (fd >= 0)
		close(fd);

	return rc;

err_out:
	rc = -1;
	goto out;
}

static const char *auth_json(struct fyai_cred *cred, struct fyai_credentials *c)
{
	fy_generic doc;

	doc = fy_mapping(auth_gb(cred),
		"type", "chatgpt", "issuer", AUTH_ISSUER,
		"client_id", c->client_id ? c->client_id : "",
		"ext_agent_host_id", c->host_id ? c->host_id : "",
		"subject", c->subject ? c->subject : "",
		"email", c->email ? c->email : "",
		"scope", c->scope ? c->scope : "",
		"access_token", c->access_token ? c->access_token : "",
		"refresh_token", c->refresh_token ? c->refresh_token : "",
		"id_token", c->id_token ? c->id_token : "",
		"expires_at", (long long)c->expires_at);
	if (!fy_str_empty(c->client_id)) {
		c->registrations = fy_assoc(auth_builder(cred),
			fy_is_mapping(c->registrations) ? c->registrations : fy_map_empty,
			c->client_id, fy_gb_internalize(auth_builder(cred), doc));
	}
	doc = fy_assoc(auth_gb(cred), doc, "registrations",
		fy_is_mapping(c->registrations) ? c->registrations : fy_map_empty);
	return fyut_emit_json_string(auth_gb(cred), doc);
}

#define AUTH_KEYRING_SERVICE "org.fyai.Auth"
#define AUTH_KEYRING_ACCOUNT "default"

static int auth_load_keyring(struct fyai_cred *cred, struct fyai_credentials *c)
{
	char *secret = NULL;
	size_t len = 0;
	int rc;

	rc = fyai_secret_store_keyring()->get(AUTH_KEYRING_SERVICE, AUTH_KEYRING_ACCOUNT,
					      &secret, &len);
	if (rc != FYAI_SECRET_OK)
		return -1;
	rc = auth_parse_content(cred, c, secret, len, "keychain");
	fyai_secret_clear_and_free(&secret, &len);
	return rc;
}

static int auth_save_keyring(struct fyai_cred *cred, struct fyai_credentials *c)
{
	const char *json;
	int rc;

	json = auth_json(cred, c);
	if (!json || !*json)
		return -1;
	rc = fyai_secret_store_keyring()->set(AUTH_KEYRING_SERVICE,
					      "fyai ChatGPT authentication",
					      AUTH_KEYRING_ACCOUNT, json, strlen(json));
	return rc == FYAI_SECRET_OK ? 0 : -1;
}

static int auth_load(struct fyai_cred *cred, struct fyai_credentials *c)
{
	const char *storage = getenv("FYAI_AUTH_STORAGE");
	int rc;

	/* A fallback file takes precedence over an unavailable keyring's old entry. */
	rc = auth_load_file(cred, c);
	if (!rc)
		return 0;
	if (storage && !strcmp(storage, "file"))
		return rc;
	return auth_load_keyring(cred, c);
}

static int auth_save(struct fyai_cred *cred, struct fyai_credentials *c)
{
	const char *storage = getenv("FYAI_AUTH_STORAGE");
	int rc;

	rc = storage && !strcmp(storage, "file") ? -1 : auth_save_keyring(cred, c);
	if (!rc) {
		rc = auth_delete_file(cred);
		if (rc)
			return rc;
		c->storage = "keyring";
		return 0;
	}

	rc = auth_save_file(cred, c);
	if (!rc) {
		c->storage = "file";
		return 0;
	}

	return -1;
}

static int auth_save_file(struct fyai_cred *cred, struct fyai_credentials *c)
{
	const char *json;
	const char *tmp = NULL;
	const char *path, *dir;
	int fd = -1, rc = -1;
	int dfd = -1;
	ssize_t wrn;
	size_t total, len;

	path = auth_path(cred, "auth.json", true);
	if (!path)
		goto err_out;

	tmp = fy_sprintfa("%s.tmp.%ld", path, (long)getpid());
	json = auth_json(cred, c);
	if (!json)
		goto err_out;
	len = strlen(json);

	fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		goto err_out;

	for (total = 0; total < len;) {
		do {
			wrn = write(fd, json + total, len - total);
		} while (wrn == -1 && (errno == EINTR || errno == EAGAIN));
		if (wrn <= 0)
			goto err_out;
		total += (size_t)wrn;
	}

	do {
		wrn = write(fd, "\n", 1);
	} while (wrn == -1 && (errno == EINTR || errno == EAGAIN));
	if (wrn != 1)
		goto err_out;

	rc = fsync(fd);
	if (rc)
		goto err_out;

	rc = close(fd);
	fd = -1;
	if (rc)
		goto err_out;

	rc = rename(tmp, path);
	if (rc)
		goto err_out;

	dir = auth_state_dir(cred);
	if (dir && *dir)
		dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		goto err_out;

	rc = fsync(dfd);
	if (rc)
		goto err_out;
	close(dfd);
	dfd = -1;

	rc = 0;
out:
	if (dfd >= 0)
		close(dfd);

	if (fd >= 0)
		close(fd);
	if (rc && tmp)
		unlink(tmp);
	return rc;

err_out:
	rc = -1;
	goto out;
}

static int auth_delete_file(struct fyai_cred *cred)
{
	const char *path;
	int rc;

	path = auth_path(cred, "auth.json", false);
	if (!*path)
		return -1;

	rc = unlink(path);
	if (rc && errno == ENOENT)
		rc = 0;

	return rc;
}

static size_t auth_write(void *ptr, size_t size, size_t nmemb, void *arg)
{
	struct auth_http *r = arg;
	size_t n;
	char *p;

	if (size && nmemb > 1024 * 1024 / size)
		return 0;
	n = size * nmemb;
	if (r->len > 1024 * 1024 - n)
		return 0;
	p = realloc(r->data, r->len + n + 1);
	if (!p)
		return 0;
	r->data = p;
	memcpy(r->data + r->len, ptr, n);
	r->len += n;
	r->data[r->len] = '\0';
	return n;
}

/*
 * One HTTP exchange on the event loop. The fetch owns its handle, headers,
 * body and response; auth_fetch_start() replaces them, so one fetch serves a
 * chain of requests. @done runs from the transfer completion, after the
 * transfer is released, with the outcome in @code and @response.status.
 */
struct auth_fetch {
	struct fyai_cred *cred;
	struct fyai_curl_transfer *transfer;
	CURL *curl;
	struct curl_slist *headers;
	struct auth_http response;
	char *body;
	CURLcode code;
	void (*done)(void *owner);
	void *owner;
};

static void auth_fetch_reset(struct auth_fetch *f)
{
	curl_easy_cleanup(f->curl);
	f->curl = NULL;
	curl_slist_free_all(f->headers);
	f->headers = NULL;
	free(f->response.data);
	memset(&f->response, 0, sizeof(f->response));
	free(f->body);
	f->body = NULL;
}

static void auth_fetch_destroy(struct auth_fetch *f)
{
	fyai_curl_transfer_destroy(f->transfer);
	f->transfer = NULL;
	auth_fetch_reset(f);
}

static void auth_fetch_complete(struct fyai_curl_transfer *transfer,
				void *userdata)
{
	struct auth_fetch *f = userdata;

	f->code = fyai_curl_collect(transfer);
	fyai_curl_transfer_destroy(transfer);
	f->transfer = NULL;
	if (f->code == CURLE_OK)
		curl_easy_getinfo(f->curl, CURLINFO_RESPONSE_CODE,
				  &f->response.status);
	f->done(f->owner);
}

/* Take @headers and @body; they are released with the fetch even on failure. */
static int auth_fetch_start(struct auth_fetch *f, const char *url, char *body,
			    struct curl_slist *headers)
{
	struct fyai_cred *cred = f->cred;

	auth_fetch_reset(f);
	f->headers = headers;
	f->body = body;
	f->curl = curl_easy_init();
	fyai_cred_error_check(cred, f->curl, err_out,
			      "auth: could not make a curl handle");
	/* Reserve SIGALRM for the watchdog. */
	curl_easy_setopt(f->curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(f->curl, CURLOPT_URL, url);
	curl_easy_setopt(f->curl, CURLOPT_WRITEFUNCTION, auth_write);
	curl_easy_setopt(f->curl, CURLOPT_WRITEDATA, &f->response);
	curl_easy_setopt(f->curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(f->curl, CURLOPT_USERAGENT, "fyai/" VERSION);
	if (body)
		curl_easy_setopt(f->curl, CURLOPT_POSTFIELDS, body);
	if (headers)
		curl_easy_setopt(f->curl, CURLOPT_HTTPHEADER, headers);
	f->transfer = fyai_curl_submit(cred->link->pump, f->curl, auth_fetch_complete, f);
	fyai_cred_error_check(cred, f->transfer, err_out,
			      "auth: could not submit the request");
	return 0;
err_out:
	return -1;
}

int fyai_auth_parse_tokens(struct fyai_cred *cred, struct fyai_credentials *c, fy_generic doc, bool refresh)
{
	const char *scope;
	long long expires;
	if (!fy_is_mapping(doc) || fy_not_equal(fy_get(doc, "token_type", ""), "Bearer"))
		return -1;
	scope = fy_get(doc, "scope", refresh && c->scope ? c->scope : "");
	if (!fyai_auth_scope_has(scope, AUTH_PLAN_SCOPE) ||
	    !fyai_auth_scope_has(scope, "resource.invoke")) {
		fyai_cred_error(cred,
				"ChatGPT plan permission was not granted; sign in again and authorize plan usage");
		return -1;
	}
	expires = fy_get(doc, "expires_in", 0LL);
	if (expires <= 0 || expires > 86400 ||
	    fy_str_empty(fy_get(doc, "access_token", "")) ||
	    fy_str_empty(fy_get(doc, "refresh_token", "")) ||
	    fy_str_empty(fy_get(doc, "id_token", "")))
		return -1;
	c->access_token = fy_gb_intern_string(auth_builder(cred), fy_get(doc, "access_token", ""));
	c->refresh_token = fy_gb_intern_string(auth_builder(cred), fy_get(doc, "refresh_token", ""));
	c->id_token = fy_gb_intern_string(auth_builder(cred), fy_get(doc, "id_token", ""));
	c->scope = fy_gb_intern_string(auth_builder(cred), scope);
	c->expires_at = time(NULL) + (time_t)expires;
	return 0;
}

enum fyai_auth_login_state {
	FYAILS_BROWSER_WAIT,
	FYAILS_TOKEN_EXCHANGE,
	FYAILS_JWKS,
	FYAILS_CREDENTIAL_WAIT,
	FYAILS_CANCELLING,		/* transfer cancelled; finish on its completion */
	FYAILS_COMPLETED,
	FYAILS_CANCELLED,
	FYAILS_FAILED,
};

struct fyai_auth_login_request {
	struct fyai_cred *cred;
	struct fyai_oauth_flow *flow;
	struct fyai_oauth_pkce pkce;
	struct fyai_curl_transfer *transfer;
	struct fyai_event_source *timer_src;
	fyai_auth_login_complete_fn complete;
	void *userdata;
	CURL *curl;
	struct curl_slist *headers;
	struct auth_http response;
	struct fyai_credentials credentials;
	char *body;
	char *redirect;
	int result;
	enum fyai_auth_login_state state;
};

static bool fyai_auth_login_state_final(enum fyai_auth_login_state state)
{
	return state == FYAILS_COMPLETED || state == FYAILS_CANCELLED ||
	       state == FYAILS_FAILED;
}

static void fyai_auth_login_http_cleanup(struct fyai_auth_login_request *request)
{
	curl_easy_cleanup(request->curl);
	request->curl = NULL;
	curl_slist_free_all(request->headers);
	request->headers = NULL;
	free(request->response.data);
	memset(&request->response, 0, sizeof(request->response));
	free(request->body);
	request->body = NULL;
}

static void fyai_auth_login_finish(struct fyai_auth_login_request *request,
				  enum fyai_auth_login_state state, int result)
{
	if (fyai_auth_login_state_final(request->state))
		return;
	if (request->flow)
		fyai_oauth_flow_finish(request->flow, !result);
	fyai_oauth_flow_destroy(request->flow);
	request->flow = NULL;
	fyai_event_source_remove(request->timer_src);
	request->timer_src = NULL;
	request->state = state;
	request->result = result;
	if (request->complete)
		request->complete(request, request->userdata);
}

static void fyai_auth_login_http_complete(struct fyai_curl_transfer *transfer,
					 void *userdata);

static int fyai_auth_login_http_submit(struct fyai_auth_login_request *request,
				       const char *url, const char *body)
{
	char *copy;

	copy = body ? strdup(body) : NULL;
	if (body && !copy)
		return -1;
	fyai_auth_login_http_cleanup(request);
	request->body = copy;
	request->curl = curl_easy_init();
	if (!request->curl)
		return -1;
	curl_easy_setopt(request->curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(request->curl, CURLOPT_URL, url);
	curl_easy_setopt(request->curl, CURLOPT_WRITEFUNCTION, auth_write);
	curl_easy_setopt(request->curl, CURLOPT_WRITEDATA, &request->response);
	curl_easy_setopt(request->curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(request->curl, CURLOPT_USERAGENT, "fyai/" VERSION);
	if (body) {
		request->headers = curl_slist_append(NULL,
			"Content-Type: application/x-www-form-urlencoded");
		if (!request->headers)
			return -1;
		curl_easy_setopt(request->curl, CURLOPT_POSTFIELDS, request->body);
		curl_easy_setopt(request->curl, CURLOPT_HTTPHEADER, request->headers);
	}
	request->transfer = fyai_curl_submit((request->cred)->link->pump, request->curl,
					    fyai_auth_login_http_complete, request);
	return request->transfer ? 0 : -1;
}

static enum fyai_event_action
fyai_auth_login_credential_timer(const struct fyai_event *ev);

static int fyai_auth_login_save(struct fyai_auth_login_request *request)
{
	struct fyai_credentials active = { .registrations = fy_invalid };
	int lockfd;
	int rc;

	lockfd = auth_lock_try(request->cred);
	if (lockfd == -2) {
		request->state = FYAILS_CREDENTIAL_WAIT;
		rc = fyai_event_add_timer(fyai_loop_get(request->cred->loop), 50, 0,
			fyai_auth_login_credential_timer, request, &request->timer_src);
		return rc ? -1 : 1;
	}
	if (lockfd < 0)
		return -1;
	rc = auth_load(request->cred, &active);
	if (!rc)
		request->credentials.registrations = active.registrations;
	rc = auth_save(request->cred, &request->credentials);
	if (!rc)
		request->cred->auth = request->credentials;
	auth_unlock(request->cred, lockfd);
	return rc;
}

static enum fyai_event_action
fyai_auth_login_credential_timer(const struct fyai_event *ev)
{
	struct fyai_auth_login_request *request;
	int rc;

	request = ev->userdata;
	request->timer_src = NULL;
	rc = fyai_auth_login_save(request);
	if (rc <= 0)
		fyai_auth_login_finish(request,
			rc ? FYAILS_FAILED : FYAILS_COMPLETED, rc ? -1 : 0);
	return FYAIEA_CONTINUE;
}

static int auth_validate_tokens(struct fyai_cred *cred,
		struct fy_generic_builder *scratch, struct fyai_credentials *c,
		fy_generic jwks, const char *nonce)
{
	struct fy_generic_builder *gb;
	fy_generic claims;

	gb = auth_builder(cred);
	claims = fyai_auth_verify_id_token(scratch, c->id_token, jwks, FYAI_AUTH_ISSUER,
					 c->client_id, nonce, c->subject, time(NULL));
	if (fy_is_invalid(claims)) {
		fyai_cred_error(cred, "OpenAI ID token validation failed");
		return -1;
	}
	c->subject = fy_gb_intern_string(gb, fy_get(claims, "sub", ""));
	c->email = fy_gb_intern_string(gb, fy_get(claims, "email", ""));
	c->account_id = c->subject;
	c->plan = "ChatGPT plan";
	return 0;
}

static void fyai_auth_login_http_complete(struct fyai_curl_transfer *transfer,
					 void *userdata)
{
	struct fyai_auth_login_request *request;
	CURLcode code;
	long status = 0;
	fy_generic doc, jwks;
	int rc;

	request = userdata;
	code = fyai_curl_collect(transfer);
	fyai_curl_transfer_destroy(transfer);
	request->transfer = NULL;
	if (request->state == FYAILS_CANCELLING ||
	    code == CURLE_ABORTED_BY_CALLBACK) {
		fyai_auth_login_finish(request, FYAILS_CANCELLED, -1);
		return;
	}
	fyai_cred_error_check(request->cred, code == CURLE_OK, failed,
			      "authentication request failed: %s",
			      curl_easy_strerror(code));
	curl_easy_getinfo(request->curl, CURLINFO_RESPONSE_CODE, &status);
	fyai_cred_error_check(request->cred, status / 100 == 2, failed,
			      "authentication request failed (HTTP %ld)",
			      status);
	if (request->state == FYAILS_TOKEN_EXCHANGE) {
		doc = fyut_parse_json_string(auth_gb(request->cred), request->response.data);
		rc = fyai_auth_parse_tokens(request->cred, &request->credentials, doc, false);
		fyai_cred_error_check(request->cred, !rc, failed,
				      "invalid subscription token response");
		request->state = FYAILS_JWKS;
		rc = fyai_auth_login_http_submit(request, AUTH_JWKS_URL, NULL);
		fyai_cred_error_check(request->cred, !rc, failed,
				      "could not fetch OpenAI signing keys");
		return;
	}
	jwks = fyut_parse_json_string(auth_gb(request->cred), request->response.data);
	rc = auth_validate_tokens(request->cred, auth_gb(request->cred),
				  &request->credentials, jwks, request->pkce.nonce);
	if (rc)
		goto failed;
	rc = fyai_auth_login_save(request);
	fyai_cred_error_check(request->cred, rc >= 0, failed,
			      "cannot save subscription credentials");
	if (!rc)
		fyai_auth_login_finish(request, FYAILS_COMPLETED, 0);
	return;
failed:
	fyai_auth_login_finish(request, FYAILS_FAILED, -1);
}

/* Query values are encoded independently; credentials never enter diagnostics. */
static char *auth_form(struct fyai_cred *cred, fy_generic values)
{
	fy_generic key, value;
	char *encoded_key, *encoded_value;
	char *out = NULL;
	char *next;
	int rc;

	out = strdup("");
	if (!out)
		return NULL;
	fy_foreach_key_value(key, value, values) {
		encoded_key = curl_easy_escape(cred->link->curl, fy_castp(&key, ""), 0);
		encoded_value = curl_easy_escape(cred->link->curl, fy_castp(&value, ""), 0);
		if (!encoded_key || !encoded_value) {
			curl_free(encoded_key);
			curl_free(encoded_value);
			free(out);
			return NULL;
		}
		rc = asprintf(&next, "%s%s%s=%s", out, *out ? "&" : "",
			      encoded_key, encoded_value);
		curl_free(encoded_key);
		curl_free(encoded_value);
		free(out);
		if (rc < 0)
			return NULL;
		out = next;
	}
	return out;
}

static int auth_register_pending(struct fyai_cred *cred, struct fyai_credentials *pending)
{
	struct fyai_credentials active = { .registrations = fy_invalid }, registration;
	const char *encoded;
	fy_generic record;
	int lockfd;
	int rc;

	lockfd = auth_lock_try(cred);
	if (lockfd < 0) {
		fyai_cred_error(
			cred, "cannot save issued registration; retry sign-in");
		return -1;
	}
	rc = auth_load(cred, &active);
	if (rc)
		credentials_clear(&active);
	registration = *pending;
	registration.access_token = registration.refresh_token = registration.id_token = "";
	registration.scope = registration.subject = registration.email = "";
	registration.expires_at = 0;
	registration.registrations = fy_invalid;
	encoded = auth_json(cred, &registration);
	record = fyut_parse_json_string(auth_gb(cred), encoded);
	/* A registration record has no registry of its own. */
	record = fy_delete_at_path(auth_gb(cred), record, "registrations");
	active.host_id = pending->host_id;
	active.registrations = fy_assoc(auth_builder(cred),
		fy_is_mapping(active.registrations) ? active.registrations : fy_map_empty,
		pending->client_id, record);
	if (fy_str_empty(active.client_id))
		active.client_id = pending->client_id;
	rc = auth_save(cred, &active);
	pending->registrations = active.registrations;
	auth_unlock(cred, lockfd);
	return rc;
}

static void fyai_auth_login_browser_ready(struct fyai_oauth_flow *flow, void *userdata)
{
	struct fyai_auth_login_request *request;
	const char *client_id;
	char *body;
	int rc;

	request = userdata;
	if (fyai_oauth_flow_state(flow) != FYAI_OAUTH_GOT_CODE) {
		fyai_cred_error(
			request->cred, "ChatGPT authorization failed (%s)",
			fyai_oauth_flow_error(flow) ? "permission declined" :
			 fyai_oauth_state_string(fyai_oauth_flow_state(flow)));
		goto failed;
	}
	client_id = fyai_oauth_flow_client_id(flow);
	if (fy_str_empty(request->credentials.client_id)) {
		if (fy_str_empty(client_id) || !strcmp(client_id, AUTH_DYNAMIC_CLIENT)) {
			fyai_cred_error(request->cred,
					"registration did not return an issued client ID");
			goto failed;
		}
		request->credentials.client_id = fy_gb_intern_string(auth_builder(request->cred), client_id);
		if (auth_register_pending(request->cred, &request->credentials))
			goto failed;
	} else if (client_id && strcmp(client_id, request->credentials.client_id)) {
		fyai_cred_error(request->cred,
				"callback client ID differs from the selected registration");
		goto failed;
	}
	body = auth_form(request->cred, fy_mapping(
		"grant_type", "authorization_code",
		"client_id", request->credentials.client_id,
		"code", fyai_oauth_flow_code(flow),
		"code_verifier", request->pkce.verifier,
		"redirect_uri", request->redirect,
		"resource", AUTH_RESOURCE));
	fyai_cred_error_check(request->cred, body, failed,
			      "could not encode token request");
	request->state = FYAILS_TOKEN_EXCHANGE;
	rc = fyai_auth_login_http_submit(request, AUTH_TOKEN_URL, body);
	free(body);
	if (!rc)
		return;
failed:
	fyai_auth_login_finish(request, FYAILS_FAILED, -1);
}

static int auth_prepare_host(struct fyai_cred *cred, struct fyai_credentials *c)
{
	unsigned char bytes[16];
	const char *host;
	int lockfd;
	int rc;

	lockfd = auth_lock_try(cred);
	if (lockfd < 0) {
		fyai_cred_error(cred,
				"cannot lock registration state; retry sign-in");
		return -1;
	}
	rc = auth_load(cred, c);
	if (rc)
		credentials_clear(c);
	if (fy_str_empty(c->host_id)) {
		rc = RAND_bytes(bytes, sizeof(bytes));
		if (rc != 1) {
			auth_unlock(cred, lockfd);
			return -1;
		}
		bytes[6] = (bytes[6] & 0x0f) | 0x40;
		bytes[8] = (bytes[8] & 0x3f) | 0x80;
		host = fy_sprintfa(
			"urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
			bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
			bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
		c->host_id = fy_gb_intern_string(auth_builder(cred), host);
		rc = auth_save(cred, c);
	} else {
		rc = 0;
	}
	auth_unlock(cred, lockfd);
	return rc;
}

struct fyai_auth_login_request *fyai_auth_login_submit(struct fyai_cred *cred,
		bool device_code, bool no_browser, const char *account, bool new_account,
		fyai_auth_login_complete_fn complete,
		void *userdata)
{
	static const unsigned short ports[] = { AUTH_PORT, AUTH_FALLBACK_PORT, 0 };
	struct fyai_auth_login_request *request;
	struct fyai_oauth_params params;
	fy_generic query, selected, registrations;
	const char *host, *selected_json;
	char *encoded;
	const char *url;
	int rc;

	if (device_code) {
		fyai_cred_error(cred,
				"ChatGPT plan registration requires browser sign-in; use --no-browser or --manual");
		return NULL;
	}
	request = calloc(1, sizeof(*request));
	fyai_cred_error_check(cred, request, err_out,
			      "could not allocate login request");
	request->cred = cred;
	request->complete = complete;
	request->userdata = userdata;
	request->result = -1;
	request->credentials.registrations = fy_invalid;
	request->state = FYAILS_BROWSER_WAIT;
	rc = auth_prepare_host(cred, &request->credentials);
	if (rc)
		goto failed;
	if (new_account && !fy_str_empty(account)) {
		fyai_cred_error(cred,
				"select an account or request a new registration, not both");
		goto failed;
	}
	if (new_account || !fy_str_empty(account)) {
		host = request->credentials.host_id;
		registrations = request->credentials.registrations;
		if (new_account) {
			credentials_clear(&request->credentials);
		} else {
			selected = fy_get(registrations, account, fy_invalid);
			if (!fy_is_mapping(selected)) {
				fyai_cred_error(cred,
						"unknown ChatGPT registration; run `fyai auth accounts`");
				goto failed;
			}
			selected_json = fyut_emit_json_string(auth_gb(cred), selected);
			if (!selected_json)
				goto failed;
			rc = auth_parse_content(cred, &request->credentials,
				selected_json, strlen(selected_json), "selected");
			if (rc)
				goto failed;
		}
		request->credentials.host_id = host;
		request->credentials.registrations = registrations;
	}
	rc = fyai_oauth_pkce_generate(&request->pkce);
	if (rc)
		goto failed;
	memset(&params, 0, sizeof(params));
	params.path = AUTH_CALLBACK_PATH;
	params.ports = ports;
	params.nports = ARRAY_SIZE(ports);
	params.state = request->pkce.state;
	params.timeout_ms = AUTH_CALLBACK_TIMEOUT_MS;
	rc = fyai_oauth_flow_start(fyai_ctx_diag(fyai_cred_ctx(cred)), fyai_loop_get(cred->loop), &params,
			fyai_auth_login_browser_ready, request, &request->flow);
	if (rc)
		goto failed;
	rc = asprintf(&request->redirect, "http://127.0.0.1:%u" AUTH_CALLBACK_PATH,
		      fyai_oauth_flow_port(request->flow));
	if (rc < 0)
		goto failed;
	query = fy_mapping(auth_gb(cred),
		"client_id", fy_str_empty(request->credentials.client_id) ?
			AUTH_DYNAMIC_CLIENT : request->credentials.client_id,
		"ext_agent_host_id", request->credentials.host_id,
		"response_type", "code", "redirect_uri", request->redirect,
		"scope", AUTH_SCOPES, "resource", AUTH_RESOURCE,
		"state", request->pkce.state, "nonce", request->pkce.nonce,
		"code_challenge_method", "S256", "code_challenge", request->pkce.challenge);
	if (fy_str_empty(request->credentials.client_id))
		query = fy_assoc(auth_gb(cred), query, "agent_name_hint", "fyai");
	/* Retained ID-token hints are omitted from printable authorization URLs. */
	else if (!fy_str_empty(request->credentials.email))
		query = fy_assoc(auth_gb(cred), query, "login_hint", request->credentials.email);
	encoded = auth_form(cred, query);
	if (!encoded)
		goto failed;
	url = fy_sprintfa(AUTH_AUTHORIZE_URL "?%s", encoded);
	free(encoded);
	if (no_browser)
		fyai_result(fyai_cred_ctx(cred), "Open this link to sign in:\n%s\n", url);
	else
		fyai_print_login_url(fyai_cred_ctx(cred), "Open this link to sign in:", "Continue with ChatGPT", url);
	if (!no_browser)
		fyai_oauth_open_browser(fyai_host_open_url_program(), url);
	return request;
failed:
	fyai_auth_login_destroy(request);
err_out:
	return NULL;
}

void fyai_auth_login_cancel(struct fyai_auth_login_request *request)
{
	if (!request || fyai_auth_login_state_final(request->state))
		return;
	if (request->transfer) {
		request->state = FYAILS_CANCELLING;
		fyai_curl_cancel(request->transfer);
		return;
	}
	fyai_auth_login_finish(request, FYAILS_CANCELLED, -1);
}

bool fyai_auth_login_done(const struct fyai_auth_login_request *request)
{
	return request && fyai_auth_login_state_final(request->state);
}

int fyai_auth_login_collect(const struct fyai_auth_login_request *request)
{
	return fyai_auth_login_done(request) ? request->result : -1;
}

void fyai_auth_login_destroy(struct fyai_auth_login_request *request)
{
	if (!request)
		return;
	if (request->transfer)
		fyai_curl_transfer_destroy(request->transfer);
	fyai_event_source_remove(request->timer_src);
	fyai_oauth_flow_destroy(request->flow);
	fyai_oauth_pkce_cleanup(&request->pkce);
	fyai_auth_login_http_cleanup(request);
	free(request->redirect);
	free(request);
}

/*
 * Refresh state machine
 * =====================
 *
 *                         lock available
 *   NEW ----------------------------------------------+
 *    |                                                |
 *    | lock busy                                      v
 *    +----> WAIT_LOCK -- timer --> WAIT_LOCK --> REQUEST_PENDING
 *                                                   |
 *                                   curl completion |
 *                                                   v
 *                                  COMPLETED / FAILED / CANCELLED
 *
 * The credential lock is always attempted with LOCK_NB. A contending fyai
 * process therefore becomes a timer-backed event source instead of blocking
 * the application loop in flock(2).
 */
enum fyai_auth_refresh_state {
	FYAIARS_NEW,
	FYAIARS_WAIT_LOCK,
	FYAIARS_REQUEST_PENDING,
	FYAIARS_COMPLETED,
	FYAIARS_CANCELLED,
	FYAIARS_FAILED,
};

struct fyai_auth_refresh_request {
	struct fyai_cred *cred;
	struct fyai_curl_transfer *transfer;
	struct fyai_event_source *timer_src;
	fyai_auth_refresh_complete_fn complete;
	void *userdata;
	CURL *curl;
	struct curl_slist *headers;
	struct auth_http response;
	char *body;
	int lockfd;
	int result;
	enum fyai_auth_refresh_state state;
	bool force;
	/* Nonzero: the tag of a token that the provider rejected. */
	uint64_t reject_tag;
	bool refreshing;
	/*
	 * The owner cancelled while the token request ran. The provider can
	 * rotate the refresh token when it reads that request, so the request
	 * goes on, and the new tokens reach the store. The owner is not told
	 * again. @owner_gone: the owner destroyed the request meanwhile, so the
	 * end of the transfer frees it.
	 */
	bool detached;
	bool owner_gone;
	struct fy_generic_builder *gb;
	fy_generic jwks;
	struct fyai_credentials credentials;
};

static bool
fyai_auth_refresh_state_final(enum fyai_auth_refresh_state state)
{
	return state == FYAIARS_COMPLETED ||
	       state == FYAIARS_CANCELLED ||
	       state == FYAIARS_FAILED;
}

static const char *
fyai_auth_refresh_state_name(enum fyai_auth_refresh_state state)
{
	switch (state) {
	case FYAIARS_NEW:
		return "new";
	case FYAIARS_WAIT_LOCK:
		return "wait-lock";
	case FYAIARS_REQUEST_PENDING:
		return "request-pending";
	case FYAIARS_COMPLETED:
		return "completed";
	case FYAIARS_CANCELLED:
		return "cancelled";
	case FYAIARS_FAILED:
		return "failed";
	}
	return "unknown";
}

static bool
fyai_auth_refresh_transition_valid(enum fyai_auth_refresh_state from,
				   enum fyai_auth_refresh_state to)
{
	switch (from) {
	case FYAIARS_NEW:
		return to == FYAIARS_WAIT_LOCK ||
		       to == FYAIARS_REQUEST_PENDING ||
		       to == FYAIARS_COMPLETED ||
		       to == FYAIARS_FAILED;
	case FYAIARS_WAIT_LOCK:
		return to == FYAIARS_REQUEST_PENDING ||
		       to == FYAIARS_COMPLETED ||
		       to == FYAIARS_CANCELLED ||
		       to == FYAIARS_FAILED;
	case FYAIARS_REQUEST_PENDING:
		return to == FYAIARS_COMPLETED ||
		       to == FYAIARS_CANCELLED ||
		       to == FYAIARS_FAILED;
	case FYAIARS_COMPLETED:
	case FYAIARS_CANCELLED:
	case FYAIARS_FAILED:
		return false;
	}
	return false;
}

static void
fyai_auth_refresh_transition(struct fyai_auth_refresh_request *request,
			     enum fyai_auth_refresh_state state)
{
	if (!fyai_auth_refresh_transition_valid(request->state, state)) {
		fyai_cred_error(request->cred,
				"invalid auth refresh transition %s -> %s",
				fyai_auth_refresh_state_name(request->state),
				fyai_auth_refresh_state_name(state));
		if (!fyai_auth_refresh_state_final(request->state))
			request->state = FYAIARS_FAILED;
		return;
	}
	if (request->cred->cfg->debug)
		fyai_cred_debug(request->cred, "auth refresh state %s -> %s",
				fyai_auth_refresh_state_name(request->state),
				fyai_auth_refresh_state_name(state));
	request->state = state;
}

static void fyai_auth_refresh_complete(
		struct fyai_curl_transfer *transfer, void *userdata)
{
	struct fyai_auth_refresh_request *request;
	struct fyai_cred *cred;
	CURLcode code;
	long status;
	int rc;

	request = userdata;
	cred = request->cred;
	status = 0;
	request->result = -1;
	code = fyai_curl_collect(transfer);
	fyai_curl_transfer_destroy(transfer);
	request->transfer = NULL;
	if (code == CURLE_ABORTED_BY_CALLBACK) {
		if (!request->detached)
			fyai_auth_refresh_transition(request, FYAIARS_CANCELLED);
		goto done;
	}
	fyai_cred_error_check(cred, code == CURLE_OK, done,
			      "token refresh request failed: %s",
			      curl_easy_strerror(code));
	curl_easy_getinfo(request->curl, CURLINFO_RESPONSE_CODE, &status);
	request->response.status = status;
	fyai_cred_error_check(cred, status / 100 == 2, done,
			"refresh failed (HTTP %ld); run `fyai auth login`",
			status);
	if (!request->refreshing) {
		request->jwks = fyut_parse_json_string(request->gb,
						       request->response.data);
		fyai_cred_error_check(cred,
				      fy_is_sequence(fy_get(request->jwks, "keys", fy_invalid)),
				      done, "invalid OpenAI signing keys");
		free(request->response.data);
		memset(&request->response, 0, sizeof(request->response));
		curl_easy_setopt(request->curl, CURLOPT_URL,
				 auth_refresh_url(cred, "/api/accounts/oauth/token"));
		curl_easy_setopt(request->curl, CURLOPT_POSTFIELDS, request->body);
		curl_easy_setopt(request->curl, CURLOPT_HTTPHEADER, request->headers);
		request->refreshing = true;
		request->transfer = fyai_curl_submit(cred->link->pump, request->curl,
			fyai_auth_refresh_complete, request);
		fyai_cred_error_check(cred, request->transfer, done,
				      "could not refresh subscription tokens");
		return;
	}
	request->credentials = cred->auth;
	rc = fyai_auth_parse_tokens(cred, &request->credentials,
		fyut_parse_json_string(request->gb, request->response.data), true);
	fyai_cred_error_check(cred, !rc, done,
			      "invalid refreshed subscription tokens");
	rc = auth_validate_tokens(cred, request->gb, &request->credentials,
				  request->jwks, NULL);
	fyai_cred_error_check(cred, !rc, done,
			      "refreshed identity could not be verified");
	rc = auth_save(cred, &request->credentials);
	fyai_cred_error_check(cred, !rc, done,
			      "failed to save refreshed tokens");
	cred->auth = request->credentials;
	request->result = 0;
	if (!request->detached)
		fyai_auth_refresh_transition(request, FYAIARS_COMPLETED);
done:
	if (!fyai_auth_refresh_state_final(request->state))
		fyai_auth_refresh_transition(request, FYAIARS_FAILED);
	auth_unlock(cred, request->lockfd);
	request->lockfd = -1;
	if (request->detached) {
		/* The owner has its answer already. */
		if (cred->auth_detached)
			cred->auth_detached--;
		request->result = -1;
		if (request->owner_gone)
			fyai_auth_refresh_destroy(request);
		return;
	}
	if (request->complete)
		request->complete(request, request->userdata);
}

static int
fyai_auth_refresh_start_locked(struct fyai_auth_refresh_request *request)
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_CREATE_ALLOCATOR | FYGBCF_SCOPE_LEADER,
	};
	struct fyai_cred *cred;

	int rc;

	cred = request->cred;
	rc = auth_load(cred, &cred->auth);
	fyai_cred_error_check(cred, !rc, err_out,
			      "could not load authentication state");
	/* Another process replaced the rejected token while this one waited. */
	if (request->reject_tag && !fy_str_empty(cred->auth.access_token) &&
	    fyai_transport_credential_tag(cred->auth.access_token) !=
	    request->reject_tag) {
		request->result = 0;
		fyai_auth_refresh_transition(request, FYAIARS_COMPLETED);
		auth_unlock(cred, request->lockfd);
		request->lockfd = -1;
		return 0;
	}
	if (!request->force &&
	    cred->auth.expires_at > time(NULL) + AUTH_REFRESH_WINDOW) {
		request->result = 0;
		fyai_auth_refresh_transition(request, FYAIARS_COMPLETED);
		auth_unlock(cred, request->lockfd);
		request->lockfd = -1;
		return 0;
	}
	fyai_cred_error_check(cred, fyai_auth_credentials_ready(&cred->auth),
			      err_out,
			      "saved login requires registration; run `fyai auth login` again");
	fyai_cred_error_check(cred,
			      cred->auth.refresh_token &&
			       *cred->auth.refresh_token,
			      err_out,
			      "authentication state has no refresh token");
	/* Signing keys must survive idle cleanup and the token request. */
	request->gb = fy_generic_builder_create(&gb_cfg);
	fyai_cred_error_check(cred, request->gb, err_out,
			      "could not allocate token refresh storage");
	request->curl = curl_easy_init();
	/* Reserve SIGALRM for the watchdog. */
	curl_easy_setopt(request->curl, CURLOPT_NOSIGNAL, 1L);

	fyai_cred_error_check(cred, request->curl, err_out,
			      "could not create token refresh transfer");
	request->body = auth_form(cred, fy_mapping(
		"grant_type", "refresh_token", "refresh_token", cred->auth.refresh_token,
		"client_id", cred->auth.client_id, "resource", AUTH_RESOURCE));
	fyai_cred_error_check(cred, request->body, err_out,
			      "could not build token refresh request");
	request->headers = curl_slist_append(request->headers,
			"Content-Type: application/x-www-form-urlencoded");
	fyai_cred_error_check(cred, request->headers, err_out,
			      "could not create token refresh headers");
	curl_easy_setopt(request->curl, CURLOPT_URL,
			 auth_refresh_url(cred, "/.well-known/jwks.json"));
	curl_easy_setopt(request->curl, CURLOPT_WRITEFUNCTION, auth_write);
	curl_easy_setopt(request->curl, CURLOPT_WRITEDATA,
			 &request->response);
	curl_easy_setopt(request->curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(request->curl, CURLOPT_USERAGENT, "fyai/" VERSION);
	curl_easy_setopt(request->curl, CURLOPT_HTTPGET, 1L);

	fyai_auth_refresh_transition(request, FYAIARS_REQUEST_PENDING);
	request->transfer = fyai_curl_submit(cred->link->pump, request->curl,
					     fyai_auth_refresh_complete,
					     request);
	fyai_cred_error_check(cred, request->transfer, err_out,
			      "could not submit token refresh");
	return 0;

err_out:
	return -1;
}

static enum fyai_event_action
fyai_auth_refresh_lock_timer(const struct fyai_event *ev)
{
	struct fyai_auth_refresh_request *request;
	int rc;

	request = ev->userdata;
	request->timer_src = NULL;
	request->lockfd = auth_lock_try(request->cred);
	if (request->lockfd == -2) {
		rc = fyai_event_add_timer(ev->loop, 50, 0,
				fyai_auth_refresh_lock_timer, request,
				&request->timer_src);
		if (!rc)
			return FYAIEA_CONTINUE;
	}
	if (request->lockfd >= 0)
		rc = fyai_auth_refresh_start_locked(request);
	else
		rc = -1;
	if (rc) {
		fyai_auth_refresh_transition(request, FYAIARS_FAILED);
		if (request->complete)
			request->complete(request, request->userdata);
	} else if (fyai_auth_refresh_state_final(request->state) &&
		   request->complete) {
		request->complete(request, request->userdata);
	}
	return FYAIEA_CONTINUE;
}

static struct fyai_auth_refresh_request *
auth_refresh_submit(struct fyai_cred *cred, bool force, uint64_t reject_tag,
		    fyai_auth_refresh_complete_fn complete, void *userdata);

struct fyai_auth_refresh_request *
fyai_auth_refresh_submit(struct fyai_cred *cred, bool force,
			 fyai_auth_refresh_complete_fn complete,
			 void *userdata)
{
	return auth_refresh_submit(cred, force, 0, complete, userdata);
}

struct fyai_auth_refresh_request *
fyai_auth_refresh_submit_rejected(struct fyai_cred *cred, uint64_t tag,
				  fyai_auth_refresh_complete_fn complete,
				  void *userdata)
{
	return auth_refresh_submit(cred, true, tag, complete, userdata);
}

static struct fyai_auth_refresh_request *
auth_refresh_submit(struct fyai_cred *cred, bool force, uint64_t reject_tag,
		    fyai_auth_refresh_complete_fn complete, void *userdata)
{
	struct fyai_auth_refresh_request *request;
	struct fyai_event_loop *el;
	int rc;

	request = calloc(1, sizeof(*request));
	fyai_cred_error_check(cred, request, err_out, "out of memory");
	request->cred = cred;
	request->complete = complete;
	request->userdata = userdata;
	request->lockfd = -1;
	request->result = -1;
	request->state = FYAIARS_NEW;
	request->force = force;
	request->reject_tag = reject_tag;
	request->credentials.registrations = fy_invalid;
	request->jwks = fy_invalid;
	request->lockfd = auth_lock_try(cred);
	if (request->lockfd == -2) {
		fyai_auth_refresh_transition(request, FYAIARS_WAIT_LOCK);
		el = fyai_loop_get(cred->loop);
		fyai_cred_error_check(cred, el, err_free,
				"could not acquire the application event loop");
		rc = fyai_event_add_timer(el, 50, 0,
				fyai_auth_refresh_lock_timer, request,
				&request->timer_src);
		fyai_cred_error_check(cred, !rc, err_free,
				      "could not wait for authentication state");
		return request;
	}
	fyai_cred_error_check(cred, request->lockfd >= 0, err_free,
			      "could not lock authentication state");
	rc = fyai_auth_refresh_start_locked(request);
	fyai_cred_error_check(cred, !rc, err_free,
			      "could not start token refresh");
	return request;

err_free:
	fyai_auth_refresh_destroy(request);
err_out:
	return NULL;
}

void fyai_auth_refresh_cancel(struct fyai_auth_refresh_request *request)
{
	if (!request || fyai_auth_refresh_state_final(request->state))
		return;
	if (request->transfer && request->refreshing) {
		/* The refresh token is on the wire: read the answer. */
		request->detached = true;
		request->cred->auth_detached++;
		fyai_auth_refresh_transition(request, FYAIARS_CANCELLED);
		if (request->complete)
			request->complete(request, request->userdata);
		return;
	}
	if (request->transfer) {
		fyai_curl_cancel(request->transfer);
		return;
	}
	fyai_event_source_remove(request->timer_src);
	request->timer_src = NULL;
	fyai_auth_refresh_transition(request, FYAIARS_CANCELLED);
	if (request->complete)
		request->complete(request, request->userdata);
}

bool fyai_auth_refresh_done(
		const struct fyai_auth_refresh_request *request)
{
	return request && fyai_auth_refresh_state_final(request->state);
}

int fyai_auth_refresh_collect(
		const struct fyai_auth_refresh_request *request)
{
	return fyai_auth_refresh_done(request) ? request->result : -1;
}

void fyai_auth_refresh_destroy(struct fyai_auth_refresh_request *request)
{
	if (!request)
		return;
	if (request->detached && request->transfer) {
		/* The end of the transfer saves the tokens and frees it. */
		request->owner_gone = true;
		return;
	}
	if (request->transfer)
		fyai_curl_transfer_destroy(request->transfer);
	fyai_event_source_remove(request->timer_src);
	auth_unlock(request->cred, request->lockfd);
	curl_easy_cleanup(request->curl);
	curl_slist_free_all(request->headers);
	if (request->gb)
		fy_generic_builder_destroy(request->gb);
	free(request->response.data);
	free(request->body);
	free(request);
}

enum fyai_auth_logout_state {
	FYAILOS_DISCOVERY,
	FYAILOS_REVOKE,
	FYAILOS_COMPLETED,
	FYAILOS_CANCELLED,
	FYAILOS_FAILED,
};

/*
 * Logout holds the credential store lock from submit to completion. The
 * remote revocation is best effort: an unconfirmed one is reported and the
 * local tokens are cleared all the same. A cancelled logout changes nothing.
 */
struct fyai_auth_logout_request {
	struct fyai_cred *cred;
	struct auth_fetch fetch;
	fyai_auth_logout_complete_fn complete;
	void *userdata;
	struct fyai_credentials credentials;
	int lockfd;
	int result;
	enum fyai_auth_logout_state state;
	bool loaded;
};

static bool auth_logout_state_final(enum fyai_auth_logout_state state)
{
	return state == FYAILOS_COMPLETED || state == FYAILOS_CANCELLED ||
	       state == FYAILOS_FAILED;
}

static void auth_logout_finish(struct fyai_auth_logout_request *request,
			       enum fyai_auth_logout_state state)
{
	struct fyai_cred *cred = request->cred;
	struct fyai_credentials *c = &request->credentials;
	int rc = 0;

	if (auth_logout_state_final(request->state))
		return;
	if (state == FYAILOS_COMPLETED && request->loaded) {
		c->access_token = c->refresh_token = c->id_token = c->scope = "";
		c->expires_at = 0;
		rc = auth_save(cred, c);
		if (rc)
			state = FYAILOS_FAILED;
	}
	auth_unlock(cred, request->lockfd);
	request->lockfd = -1;
	if (state != FYAILOS_CANCELLED) {
		credentials_clear(&cred->auth);
		cred->cfg->chatgpt_auth = false;
	}
	request->state = state;
	request->result = state == FYAILOS_COMPLETED ? 0 : -1;
	if (request->complete)
		request->complete(request, request->userdata);
}

static void auth_logout_unconfirmed(struct fyai_auth_logout_request *request)
{
	fyai_cred_notice(request->cred,
			 "remote revocation was not confirmed; disconnect fyai in ChatGPT Settings");
	auth_logout_finish(request, FYAILOS_COMPLETED);
}

static void auth_logout_fetched(void *owner)
{
	struct fyai_auth_logout_request *request = owner;
	struct auth_fetch *f = &request->fetch;
	struct fyai_cred *cred = request->cred;
	struct curl_slist *headers;
	fy_generic discovery;
	const char *endpoint;
	char *body;
	int rc;

	if (f->code == CURLE_ABORTED_BY_CALLBACK) {
		auth_logout_finish(request, FYAILOS_CANCELLED);
		return;
	}
	if (request->state == FYAILOS_REVOKE) {
		if (f->code == CURLE_OK && f->response.status == 200)
			auth_logout_finish(request, FYAILOS_COMPLETED);
		else
			auth_logout_unconfirmed(request);
		return;
	}
	if (f->code != CURLE_OK || f->response.status != 200)
		goto unconfirmed;
	discovery = fyut_parse_json_string(auth_gb(cred), f->response.data);
	endpoint = fy_get(discovery, "revocation_endpoint", "");
	if (strncmp(endpoint, AUTH_ISSUER "/", strlen(AUTH_ISSUER "/")))
		goto unconfirmed;
	body = auth_form(cred, fy_mapping("token", request->credentials.refresh_token,
		"token_type_hint", "refresh_token",
		"client_id", request->credentials.client_id));
	if (!body)
		goto unconfirmed;
	headers = curl_slist_append(NULL, "Content-Type: application/x-www-form-urlencoded");
	request->state = FYAILOS_REVOKE;
	rc = auth_fetch_start(f, endpoint, body, headers);
	if (rc)
		goto unconfirmed;
	return;
unconfirmed:
	auth_logout_unconfirmed(request);
}

struct fyai_auth_logout_request *
fyai_auth_logout_submit(struct fyai_cred *cred,
			fyai_auth_logout_complete_fn complete, void *userdata)
{
	struct fyai_auth_logout_request *request;
	struct fyai_credentials *c;
	int rc;

	request = calloc(1, sizeof(*request));
	fyai_cred_error_check(cred, request, err_out, "out of memory");
	request->cred = cred;
	request->complete = complete;
	request->userdata = userdata;
	request->state = FYAILOS_DISCOVERY;
	request->result = -1;
	request->fetch.cred = cred;
	request->fetch.done = auth_logout_fetched;
	request->fetch.owner = request;
	c = &request->credentials;
	c->registrations = fy_invalid;
	request->lockfd = auth_lock_try(cred);
	fyai_cred_error_check(cred, request->lockfd >= 0, err_lock,
			      "cannot lock credential store; retry logout");
	request->loaded = !auth_load(cred, c);
	if (!request->loaded || fy_str_empty(c->refresh_token) ||
	    fy_str_empty(c->client_id)) {
		auth_logout_finish(request, FYAILOS_COMPLETED);
		return request;
	}
	rc = auth_fetch_start(&request->fetch,
			      AUTH_ISSUER "/.well-known/openid-configuration",
			      NULL, NULL);
	fyai_cred_error_check(cred, !rc, err_destroy, "could not start logout");
	return request;

err_destroy:
	fyai_auth_logout_destroy(request);
	return NULL;
err_lock:
	free(request);
err_out:
	return NULL;
}

void fyai_auth_logout_cancel(struct fyai_auth_logout_request *request)
{
	if (!request || auth_logout_state_final(request->state))
		return;
	if (request->fetch.transfer)
		fyai_curl_cancel(request->fetch.transfer);
	else
		auth_logout_finish(request, FYAILOS_CANCELLED);
}

bool fyai_auth_logout_done(const struct fyai_auth_logout_request *request)
{
	return request && auth_logout_state_final(request->state);
}

int fyai_auth_logout_collect(const struct fyai_auth_logout_request *request)
{
	return fyai_auth_logout_done(request) ? request->result : -1;
}

void fyai_auth_logout_destroy(struct fyai_auth_logout_request *request)
{
	if (!request)
		return;
	auth_fetch_destroy(&request->fetch);
	auth_unlock(request->cred, request->lockfd);
	free(request);
}

int fyai_auth_apply_headers(struct fyai_cred *cred, struct curl_slist **headers)
{
	const char *bearer;
	int rc;

	/* The transport adds the headers of the login. */
	if (fyai_auth_uses_transport(cred->cfg))
		return 0;
	if (!cred->cfg->chatgpt_auth || !fyai_auth_credentials_ready(&cred->auth) ||
	    !cred->cfg->api_url || strcmp(cred->cfg->api_url, OPENAI_RESPONSES_URL))
		return -1;
	bearer = fy_sprintfa("Authorization: Bearer %s", cred->auth.access_token);
	rc = fynet_append_header(headers, bearer);
	return rc;
}

int fyai_auth_store_load(struct fyai_cred *cred)
{
	if (!fyai_transient_get(cred->transient))
		return -1;
	return auth_load(cred, &cred->auth);
}

bool fyai_auth_login_available(struct fyai_cred *cred)
{
	struct fyai_credentials c = { .registrations = fy_invalid };

	return !auth_load(cred, &c) && fyai_auth_credentials_ready(&c);
}

bool fyai_auth_store_ready(const struct fyai_cred *cred)
{
	return fyai_auth_credentials_ready(&cred->auth);
}

bool fyai_auth_store_fresh(const struct fyai_cred *cred)
{
	return cred->auth.access_token && *cred->auth.access_token &&
	       cred->auth.expires_at > time(NULL) + AUTH_REFRESH_WINDOW;
}

time_t fyai_auth_store_due_at(const struct fyai_cred *cred)
{
	if (!cred->auth.access_token || !*cred->auth.access_token ||
	    !cred->auth.expires_at)
		return 0;
	return cred->auth.expires_at - AUTH_REFRESH_WINDOW;
}

bool fyai_auth_store_valid(const struct fyai_cred *cred)
{
	return cred->auth.access_token && *cred->auth.access_token &&
	       cred->auth.expires_at > time(NULL);
}

const char *fyai_auth_store_token(const struct fyai_cred *cred)
{
	return cred->auth.access_token;
}

const char *fyai_auth_chatgpt_url(void)
{
	return OPENAI_RESPONSES_URL;
}

bool fyai_auth_uses_transport(const struct fyai_cfg *cfg)
{
	return cfg->api_key_ref && !strcmp(cfg->api_key_ref, FYAI_AUTH_CHATGPT_REF);
}

int fyai_auth_chatgpt_eligible(const struct fyai_cfg *cfg, const char **why)
{
	if (!cfg->provider || fy_not_equal(cfg->provider, "openai")) {
		*why = "ChatGPT subscriptions support only the OpenAI provider";
		return -ENOTSUP;
	}
	if (!fyai_grammar(cfg)->chatgpt || cfg->response_chain) {
		*why = "ChatGPT requires Responses API with "
		       "response_chain disabled";
		return -EINVAL;
	}
	if (cfg->api_url && fy_not_equal(cfg->api_url, OPENAI_RESPONSES_URL)) {
		*why = "refusing to send ChatGPT credentials to custom api_url";
		return -EINVAL;
	}
	return 0;
}

/*
 * Choose the credentials. A token that is due is not renewed here: the
 * request that uses it waits for the refresh (fyai_cred_prepare()).
 */
int fyai_auth_resolve(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const char *why = NULL;
	bool want_chatgpt, idle = fyai_cfg_session_mode(cfg) && !cfg->agent_child;
	int rc;

	cfg->chatgpt_auth = false;
	if (cfg->no_auth || fyai_api_local(cfg->api_mode))
		return 0;

	if (ctx->transport->client) {
		want_chatgpt = fyai_auth_uses_transport(cfg) ||
			cfg->auth_mode == FYAI_AUTH_CHATGPT;
		if (fyai_auth_uses_transport(cfg))
			cfg->api_key_ref = NULL;
		rc = fyai_auth_chatgpt_eligible(cfg, &why);
		if (!rc && cfg->auth_mode != FYAI_AUTH_API_KEY &&
		    (want_chatgpt ||
		     (!fyai_transport_have_credential(ctx->transport, cfg) &&
		      fyai_transport_have_source(ctx->transport, FYAI_AUTH_CHATGPT_REF)))) {
			cfg->api_key_ref = FYAI_AUTH_CHATGPT_REF;
			goto chatgpt;
		}
		if (rc && cfg->auth_mode == FYAI_AUTH_CHATGPT && !idle) {
			fyai_error(ctx, "%s", why);
			return -1;
		}
		return 0;
	}

	want_chatgpt = cfg->auth_mode == FYAI_AUTH_CHATGPT ||
		(cfg->auth_mode == FYAI_AUTH_AUTO && (!cfg->api_key || !*cfg->api_key));

	if (!want_chatgpt)
		return 0;

	rc = fyai_auth_chatgpt_eligible(cfg, &why);
	if (idle && rc)
		return 0;
	if (rc == -ENOTSUP) {
		if (cfg->auth_mode == FYAI_AUTH_CHATGPT)
			fyai_error(ctx, "%s", why);
		return cfg->auth_mode == FYAI_AUTH_CHATGPT ? -1 : 0;
	}
	if (rc) {
		fyai_error(ctx, "%s", why);
		return -1;
	}

	/*
	 * A record without an access token is the client registration that a
	 * logout keeps: the user is signed out, as `auth status` says, and
	 * auto mode goes on without a login. A record with a token that lacks
	 * the plan scope is a login that must be made again.
	 */
	if (auth_load(ctx->cred, &ctx->cred->auth) ||
	    fy_str_empty(ctx->cred->auth.access_token)) {
		if (cfg->auth_mode != FYAI_AUTH_CHATGPT || idle)
			return 0;
		fyai_error(ctx, "not logged in; run `fyai auth login`");
		return -1;
	}
	if (!fyai_auth_credentials_ready(&ctx->cred->auth)) {
		if (idle)
			return 0;
		fyai_error(ctx, "saved login does not authorize ChatGPT plan usage; run `fyai auth login` again");
		return -1;
	}
chatgpt:
	cfg->chatgpt_auth = true;
	cfg->api_url = OPENAI_RESPONSES_URL;
	cfg->stream = true;
	cfg->token_extents = false;
	cfg->response_compaction_supported = false;
	return 0;
}

enum fyai_auth_models_state {
	FYAIMS_PENDING,
	FYAIMS_COMPLETED,
	FYAIMS_CANCELLED,
	FYAIMS_FAILED,
};

struct fyai_auth_models_request {
	struct fyai_cred *cred;
	struct auth_fetch fetch;
	fyai_auth_models_complete_fn complete;
	void *userdata;
	struct fyai_cred_waiter waiter;	/* queued while the login refreshes */
	enum fyai_auth_models_state state;
};

static void auth_models_fetched(void *owner)
{
	struct fyai_auth_models_request *request = owner;
	struct auth_fetch *f = &request->fetch;
	struct fyai_cred *cred = request->cred;

	if (f->code == CURLE_ABORTED_BY_CALLBACK) {
		request->state = FYAIMS_CANCELLED;
	} else if (f->code == CURLE_OK && f->response.status / 100 == 2) {
		request->state = FYAIMS_COMPLETED;
	} else {
		if (f->response.status)
			fyai_cred_error(cred,
					"model discovery failed (HTTP %ld)",
					f->response.status);
		else
			fyai_cred_error(cred, "model discovery failed");
		request->state = FYAIMS_FAILED;
	}
	if (request->complete)
		request->complete(request, request->userdata);
}

/* Start the fetch of the model list; the credentials are current. */
static int auth_models_start(struct fyai_auth_models_request *request)
{
	struct fyai_cred *cred = request->cred;
	struct curl_slist *headers = NULL;
	int rc;

	rc = fyai_auth_apply_headers(cred, &headers);
	fyai_cred_error_check(cred, !rc, err_out,
			      "model discovery: no usable credentials");
	request->fetch.cred = cred;
	request->fetch.done = auth_models_fetched;
	request->fetch.owner = request;
	rc = auth_fetch_start(&request->fetch, AUTH_RESOURCE "/models", NULL,
			      headers);
	fyai_cred_error_check(cred, !rc, err_out,
			      "could not start model discovery");
	return 0;

err_out:
	return -1;
}

/* The refresh that the fetch waited for has ended. */
static void auth_models_waiter_run(struct fyai_cred_waiter *w, int result)
{
	struct fyai_auth_models_request *request = w->userdata;

	if (result < 0 || auth_models_start(request))
		request->state = FYAIMS_FAILED;
	else
		return;
	if (request->complete)
		request->complete(request, request->userdata);
}

struct fyai_auth_models_request *
fyai_auth_models_submit(struct fyai_cred *cred,
			fyai_auth_models_complete_fn complete, void *userdata)
{
	struct fyai_auth_models_request *request;
	int rc;

	if (fyai_auth_uses_transport(cred->cfg)) {
		fyai_cred_error(cred,
				"model discovery is not available with "
				"credential isolation");
		return NULL;
	}
	rc = fyai_auth_resolve(fyai_cred_ctx(cred));
	if (rc || !cred->cfg->chatgpt_auth)
		return NULL;
	request = calloc(1, sizeof(*request));
	fyai_cred_error_check(cred, request, err_out, "out of memory");
	request->cred = cred;
	request->complete = complete;
	request->userdata = userdata;
	request->state = FYAIMS_PENDING;
	request->waiter.run = auth_models_waiter_run;
	request->waiter.userdata = request;
	/* A token that is due makes the fetch wait for the refresh. */
	rc = fyai_cred_prepare(cred, "oauth:chatgpt", &request->waiter, false);
	if (rc < 0) {
		fyai_cred_error(cred, "model discovery: no usable login");
		goto err_destroy;
	}
	if (rc > 0)
		return request;
	rc = auth_models_start(request);
	if (rc)
		goto err_destroy;
	return request;

err_destroy:
	fyai_auth_models_destroy(request);
err_out:
	return NULL;
}

void fyai_auth_models_cancel(struct fyai_auth_models_request *request)
{
	if (!request || request->state != FYAIMS_PENDING)
		return;
	if (request->fetch.transfer) {
		fyai_curl_cancel(request->fetch.transfer);
	} else if (request->waiter.queued) {
		/* The fetch has not started: it ends here, once. */
		fyai_cred_waiter_cancel(request->cred, &request->waiter);
		request->state = FYAIMS_CANCELLED;
		if (request->complete)
			request->complete(request, request->userdata);
	}
}

bool fyai_auth_models_done(const struct fyai_auth_models_request *request)
{
	return request && request->state != FYAIMS_PENDING;
}

fy_generic fyai_auth_models_collect(const struct fyai_auth_models_request *request,
				    struct fy_generic_builder *gb, bool full)
{
	fy_generic doc, models, m, out = fy_seq_empty, providers, item;
	const char *slug;
	bool active;

	if (!request || request->state != FYAIMS_COMPLETED)
		return fy_invalid;
	doc = fyut_parse_json_string(gb, request->fetch.response.data);
	if (fy_is_invalid(doc))
		return fy_invalid;
	models = fy_get(doc, "models");
	if (!fy_is_sequence(models))
		return fy_invalid;
	providers = fy_sequence(gb, fy_value(gb, "chatgpt"));
	fy_foreach(m, models) {
		slug = fy_get(m, "slug", "");
		if (!*slug)
			slug = fy_get(m, "id", "");
		if (!*slug)
			continue;
		if (fy_not_equal(fy_get(m, "visibility", ""), "list"))
			continue;
		active = request->cred->cfg->model &&
			 fy_equal(request->cred->cfg->model, slug);
		item = fy_null_filtered_mapping(gb,
			"name", fy_value(gb, slug),
			"active", active,
			"providers", providers,
			"available_providers", providers,
			"context_window", fy_get(m, "context_window", 0LL),
			"max_output_tokens", fy_get(m, "max_output_tokens", 0LL),
			"open_source", false,
			"display_name", full ? fy_get(m, "display_name", fy_null) : fy_null,
			"modalities", fy_null,
			"capabilities", full ? fy_get(m, "supported_reasoning_levels", fy_seq_empty) : fy_null);
		out = fy_append(gb, out, item);
	}
	return out;
}

void fyai_auth_models_destroy(struct fyai_auth_models_request *request)
{
	if (!request)
		return;
	if (request->waiter.queued)
		fyai_cred_waiter_cancel(request->cred, &request->waiter);
	auth_fetch_destroy(&request->fetch);
	free(request);
}

fy_generic fyai_auth_accounts_data(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	struct fyai_credentials c = { .registrations = fy_invalid };
	fy_generic key, record;
	fy_generic accounts = fy_seq_empty;

	if (auth_load(ctx->cred, &c))
		return accounts;
	fy_foreach_key_value(key, record, c.registrations) {
		accounts = fy_append(gb, accounts, fy_mapping(gb,
			"client_id", key, "email", fy_get(record, "email", ""),
			"subject", fy_get(record, "subject", ""),
			"active", fy_equal(key, c.client_id ? c.client_id : ""),
			"signed_in", !fy_str_empty(fy_get(record, "access_token", ""))));
	}
	return accounts;
}

static const char *auth_effective_method(struct fyai_ctx *ctx, bool logged_in)
{
	struct fyai_cfg *cfg = ctx->cfg;

	if (cfg->auth_mode == FYAI_AUTH_API_KEY)
		return "api-key";
	if (cfg->auth_mode == FYAI_AUTH_CHATGPT)
		return logged_in ? "chatgpt" : "unavailable";
	/* A key is at the transport, unless the transport holds the login. */
	if ((cfg->api_key && *cfg->api_key) ||
	    (ctx->transport->client && !fyai_auth_uses_transport(cfg)))
		return "api-key";
	return logged_in ? "chatgpt" : "unavailable";
}

/* Return the status data without choosing an output format. */
fy_generic fyai_auth_status_data(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb, bool info)
{
	struct fyai_credentials c = { .registrations = fy_invalid };
	fy_generic doc;
	char when[64] = "unknown";
	struct tm tm;

	if (auth_load(ctx->cred, &c) || !fyai_auth_credentials_ready(&c))
		return fy_mapping(gb,
			"provider", "openai", "status", "signed_out",
			"configured_mode", fyai_auth_mode_string(ctx->cfg->auth_mode),
			"client_id", c.client_id ? c.client_id : "",
			"plan_usage_authorized", fyai_auth_credentials_ready(&c),
			"effective_method", auth_effective_method(ctx, false));
	if (c.expires_at && gmtime_r(&c.expires_at, &tm))
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	if (info)
		doc = fy_mapping(gb,
			"provider", "openai", "status", "signed_in",
			"configured_mode", fyai_auth_mode_string(ctx->cfg->auth_mode),
			"client_id", c.client_id ? c.client_id : "",
			"plan_usage_authorized", fyai_auth_credentials_ready(&c),
			"effective_method", auth_effective_method(ctx, true),
			"auth", "chatgpt", "email", c.email ? c.email : "",
			"account_id", c.account_id, "plan", c.plan ? c.plan : "",
			"expires_at", when, "storage", c.storage ? c.storage : "file",
			"fedramp", c.fedramp);
	else
		doc = fy_mapping(gb,
			"provider", "openai", "status", "signed_in",
			"configured_mode", fyai_auth_mode_string(ctx->cfg->auth_mode),
			"client_id", c.client_id ? c.client_id : "",
			"plan_usage_authorized", fyai_auth_credentials_ready(&c),
			"effective_method", auth_effective_method(ctx, true),
			"auth", "chatgpt", "email", c.email ? c.email : "",
			"account_id", c.account_id, "plan", c.plan ? c.plan : "",
			"expires_at", when, "fedramp", c.fedramp);
	credentials_clear(&c);
	return doc;
}

fy_generic fyai_auth_status_overlay(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb, fy_generic doc)
{
	if (!fy_is_mapping(doc))
		return fy_invalid;
	doc = fy_assoc(gb, doc, "configured_mode",
		       fyai_auth_mode_string(ctx->cfg->auth_mode));
	return fy_assoc(gb, doc, "effective_method",
		auth_effective_method(ctx,
			fy_equal(fy_get(doc, "status", ""), "signed_in")));
}

int fyai_auth_usage(struct fyai_ctx *ctx, struct fy_generic_builder *out_gb,
			bool chatgpt, fy_generic *datap)
{
	fy_generic stats = fyai_stats_data(ctx, out_gb);
	fy_generic data;

	data = fy_mapping(out_gb,
		"scope", "Selected conversation",
		"calls", fy_get(stats, "calls", 0LL),
		"input_tokens", fy_get(stats, "input", 0LL),
		"cached_tokens", fy_get(stats, "cached", 0LL),
		"output_tokens", fy_get(stats, "output", 0LL),
		"total_tokens", fy_get(stats, "total", 0LL));
	/* Only the ChatGPT subscription has a plan and settings to name. */
	if (chatgpt) {
		data = fy_assoc(out_gb, data,
			"plan", !ctx->cred ? "" :
				fy_get(fyai_auth_status_data(ctx, out_gb, true),
				       "plan", ""));
		data = fy_assoc(out_gb, data, "plan_remaining",
			"Unavailable through the documented direct-client API");
		data = fy_assoc(out_gb, data,
			"usage", "https://chatgpt.com/settings/usage");
		data = fy_assoc(out_gb, data, "message",
			"Review account-wide app limits and credit permissions "
			"in ChatGPT Settings");
	}
	*datap = data;
	return fy_is_valid(*datap) ? 0 : -1;
}

struct auth_login_sync {
	volatile bool done;
};

static void
auth_login_sync_complete(struct fyai_auth_login_request *request,
			 void *userdata)
{
	struct auth_login_sync *sync;

	if (!fyai_auth_login_done(request))
		return;
	sync = userdata;
	sync->done = true;
}

int fyai_auth_login_redirect(struct fyai_auth_login_request *request,
			     const char *url)
{
	size_t len;
	char *redirect_request;

	if (request->state != FYAILS_BROWSER_WAIT) {
		fyai_cred_error(request->cred,
				"login is no longer waiting for a callback");
		return -1;
	}
	len = strlen(request->redirect);
	if (strncmp(url, request->redirect, len) || url[len] != '?' ||
	    strpbrk(url, " \t\r\n")) {
		fyai_cred_error(request->cred,
				"paste the complete callback URL from this login attempt, not a bare token or code");
		return -1;
	}
	redirect_request = fy_sprintfa("GET %s HTTP/1.1\r\n", url);
	fyai_oauth_flow_redirect(request->flow, redirect_request);
	return 0;
}

int fyai_auth_login(struct fyai_ctx *ctx, bool device_code, bool no_browser,
		    bool manual, const char *account, bool new_account)
{
	struct fyai_auth_login_request *request;
	struct fyai_event_loop *el;
	struct auth_login_sync sync;
	char line[8192];
	int rc;

	memset(&sync, 0, sizeof(sync));
	request = fyai_auth_login_submit(ctx->cred, device_code, no_browser || manual,
					 account, new_account, auth_login_sync_complete, &sync);
	fyai_error_check(ctx, request, err_out,
			 "could not start authentication login");
	el = fyai_ctx_loop(ctx);
	fyai_error_check(ctx, el, err_destroy,
			 "could not acquire the application event loop");
	if (manual) {
		fyai_result(ctx, "Paste the complete redirect URL: ");
		if (!fgets(line, sizeof(line), stdin)) {
			fyai_auth_login_cancel(request);
		} else {
			line[strcspn(line, "\r\n")] = '\0';
			if (fyai_auth_login_redirect(request, line))
				fyai_auth_login_cancel(request);
		}
	}
	rc = 0;
	while (!sync.done && !fyai_loop_interrupted(ctx->loop)) {
		rc = fyai_event_loop_step(el, -1);
		if (rc < 0)
			break;
	}
	if (fyai_loop_interrupted(ctx->loop)) {
		fyai_event_interrupt_ack(ctx->loop);
		fyai_auth_login_cancel(request);
	}
	while (!sync.done && rc >= 0) {
		rc = fyai_event_loop_step(el, -1);
		if (rc < 0)
			break;
	}
	fyai_error_check(ctx, rc >= 0 && sync.done, err_destroy,
			 "authentication login did not complete");
	rc = fyai_auth_login_collect(request);
	fyai_auth_login_destroy(request);
	if (!rc)
		fyai_result(ctx, "auth: login succeeded\n");
	return rc;

err_destroy:
	fyai_auth_login_destroy(request);
err_out:
	return -1;
}

void fyai_auth_drain(struct fyai_cred *cred)
{
	struct timespec t0, t;

	if (!cred->auth_detached || !fyai_loop_peek(cred->loop))
		return;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (cred->auth_detached) {
		if (fyai_event_loop_step(fyai_loop_peek(cred->loop), 100) < 0)
			break;
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (t.tv_sec - t0.tv_sec >= AUTH_DRAIN_S)
			break;
	}
	if (cred->auth_detached)
		fyai_cred_error(cred,
				"a token refresh was still out at exit; its answer is lost");
	cred->auth_detached = 0;
}

void fyai_auth_cleanup(struct fyai_cred *cred)
{
	fyai_cred_release(cred);
	credentials_clear(&cred->auth);
	cred->cfg->auth_state_dir = NULL;
	if (cred->auth_gb) {
		fy_generic_builder_destroy(cred->auth_gb);
		cred->auth_gb = NULL;
	}
}
