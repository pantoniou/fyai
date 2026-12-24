/* SPDX-License-Identifier: MIT */
#ifndef FYAI_AUTH_H
#define FYAI_AUTH_H

#include <stdbool.h>
#include <time.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_ctx;
struct fyai_cred;
struct fyai_auth_refresh_request;
struct fyai_auth_login_request;

typedef void (*fyai_auth_refresh_complete_fn)(
		struct fyai_auth_refresh_request *request, void *userdata);
typedef void (*fyai_auth_login_complete_fn)(
		struct fyai_auth_login_request *request, void *userdata);

enum fyai_auth_mode {
	FYAI_AUTH_AUTO,
	FYAI_AUTH_API_KEY,
	FYAI_AUTH_CHATGPT,
};

/* Credential strings live in the authentication builder. */
struct fyai_credentials {
	const char *client_id;
	const char *host_id;
	const char *subject;
	const char *scope;
	fy_generic registrations;
	const char *access_token;
	const char *refresh_token;
	const char *id_token;
	const char *account_id;
	const char *email;
	const char *plan;
	bool fedramp;
	time_t expires_at;
	const char *storage;
};

bool fyai_auth_credentials_ready(const struct fyai_credentials *c);
/* Token strings are copied into ctx's authentication builder. */
int fyai_auth_parse_tokens(struct fyai_cred *cred, struct fyai_credentials *c,
			  fy_generic doc, bool refresh);
const char *fyai_auth_mode_string(enum fyai_auth_mode mode);
fy_generic fyai_auth_status_data(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb, bool info);
/*
 * Replace the mode and the method of status data that another process made:
 * they follow the configuration of this image. Returns fy_invalid when @doc is
 * not a mapping.
 */
fy_generic fyai_auth_status_overlay(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb, fy_generic doc);
int fyai_auth_login(struct fyai_ctx *ctx, bool device_code,
		    bool no_browser, bool manual, const char *account, bool new_account);
fy_generic fyai_auth_accounts_data(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb);

struct fyai_auth_logout_request;
typedef void (*fyai_auth_logout_complete_fn)(
		struct fyai_auth_logout_request *request, void *userdata);

/*
 * Revoke the refresh token at the issuer and clear the local tokens, on the
 * event loop. The request holds the credential store lock until it completes;
 * @complete runs once, possibly before submit returns. A cancelled request
 * changes nothing. Returns NULL with the cause raised.
 */
struct fyai_auth_logout_request *
fyai_auth_logout_submit(struct fyai_cred *cred,
			fyai_auth_logout_complete_fn complete, void *userdata);
void fyai_auth_logout_cancel(struct fyai_auth_logout_request *request);
bool fyai_auth_logout_done(const struct fyai_auth_logout_request *request);
int fyai_auth_logout_collect(const struct fyai_auth_logout_request *request);
void fyai_auth_logout_destroy(struct fyai_auth_logout_request *request);
/* Return recorded conversation usage and the plan-settings link in out_gb. */
int fyai_auth_usage(struct fyai_ctx *ctx, struct fy_generic_builder *out_gb,
		    bool chatgpt, fy_generic *datap);
/*
 * Choose the credentials of the request. It never waits: a token that is due
 * is renewed on the loop by the request that needs it (fyai_cred_prepare()).
 */
int fyai_auth_resolve(struct fyai_ctx *ctx);
struct fyai_auth_refresh_request *
fyai_auth_refresh_submit(struct fyai_cred *cred, bool force,
			 fyai_auth_refresh_complete_fn complete,
			 void *userdata);
/*
 * Renew the login because the provider rejected the token with @tag
 * (fyai_transport_credential_tag()). When the store holds another token by the
 * time the store lock is taken, the refresh ends with no request.
 */
struct fyai_auth_refresh_request *
fyai_auth_refresh_submit_rejected(struct fyai_cred *cred, uint64_t tag,
				  fyai_auth_refresh_complete_fn complete,
				  void *userdata);
void fyai_auth_refresh_cancel(struct fyai_auth_refresh_request *request);
bool fyai_auth_refresh_done(
		const struct fyai_auth_refresh_request *request);
int fyai_auth_refresh_collect(
		const struct fyai_auth_refresh_request *request);
void fyai_auth_refresh_destroy(struct fyai_auth_refresh_request *request);
struct fyai_auth_login_request *
fyai_auth_login_submit(struct fyai_cred *cred, bool device_code,
		       bool no_browser, const char *account, bool new_account,
		       fyai_auth_login_complete_fn complete,
		       void *userdata);
/* Validate a pasted complete callback URL without storing it. */
int fyai_auth_login_redirect(struct fyai_auth_login_request *request,
			     const char *url);
void fyai_auth_login_cancel(struct fyai_auth_login_request *request);
bool fyai_auth_login_done(const struct fyai_auth_login_request *request);
int fyai_auth_login_collect(const struct fyai_auth_login_request *request);
void fyai_auth_login_destroy(struct fyai_auth_login_request *request);
int fyai_auth_apply_headers(struct fyai_cred *cred,
			    struct curl_slist **headers);

/*
 * Load stored credentials into ctx; return -1 if no login is available.
 * Token pointers are borrowed from ctx until the next load.
 * Fresh tokens do not need a refresh; valid tokens have not expired.
 */
int fyai_auth_store_load(struct fyai_cred *cred);
bool fyai_auth_store_fresh(const struct fyai_cred *cred);
/* The time at which the loaded token is due for a refresh, or 0 for none. */
time_t fyai_auth_store_due_at(const struct fyai_cred *cred);
bool fyai_auth_store_valid(const struct fyai_cred *cred);
const char *fyai_auth_store_token(const struct fyai_cred *cred);
/* True when the loaded login holds a registration that authorizes the plan. */
bool fyai_auth_login_available(struct fyai_cred *cred);
bool fyai_auth_store_ready(const struct fyai_cred *cred);
/* The credential source that names the login held by the transport. */
#define FYAI_AUTH_CHATGPT_REF "oauth:chatgpt"

struct fyai_cfg;

/* Is the login at the transport for this configuration? */
bool fyai_auth_uses_transport(const struct fyai_cfg *cfg);
/*
 * Can the ChatGPT login serve this configuration? Return 0, -ENOTSUP for a
 * provider it does not serve, or -EINVAL for a grammar or endpoint it cannot
 * use; @why names the reason.
 */
int fyai_auth_chatgpt_eligible(const struct fyai_cfg *cfg, const char **why);

/* The Responses endpoint of the subscription. */
const char *fyai_auth_chatgpt_url(void);
/*
 * Whether a request that got @status is sent again after a refresh of the
 * credentials. @refreshed is true when that request has refreshed them
 * already: a request refreshes once.
 */

struct fyai_auth_models_request;
typedef void (*fyai_auth_models_complete_fn)(
		struct fyai_auth_models_request *request, void *userdata);

/*
 * Fetch the model list of the ChatGPT account on the event loop. @complete
 * runs once from the loop. Returns NULL with the cause raised.
 */
struct fyai_auth_models_request *
fyai_auth_models_submit(struct fyai_cred *cred,
			fyai_auth_models_complete_fn complete, void *userdata);
void fyai_auth_models_cancel(struct fyai_auth_models_request *request);
bool fyai_auth_models_done(const struct fyai_auth_models_request *request);
/* Build the rows in @gb; fy_invalid when the request did not complete. */
fy_generic fyai_auth_models_collect(const struct fyai_auth_models_request *request,
				    struct fy_generic_builder *gb, bool full);
void fyai_auth_models_destroy(struct fyai_auth_models_request *request);
void fyai_auth_cleanup(struct fyai_cred *cred);

/*
 * Wait for a token request that a cancel detached, so that a rotated refresh
 * token is saved before the invocation ends. Call it before the curl handles
 * are released. The wait is bounded.
 */
void fyai_auth_drain(struct fyai_cred *cred);

#endif
