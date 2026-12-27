/*
 * fyai_oauth.h - provider-agnostic OAuth 2.0 authorization-code mechanics
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_OAUTH_H
#define FYAI_OAUTH_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai_event.h"
#include <libfyaml/libfyaml-util.h>

/* The parts of an authorization-code + PKCE login that do not depend on who
 * the provider is. */

struct fyai_diag;

/* PKCE (RFC 7636) parameters plus the CSRF state, all base64url without
 * padding. */
struct fyai_oauth_pkce {
	char *verifier;		/* sent at token exchange */
	char *challenge;	/* S256(verifier), sent at authorize */
	char *state;		/* echoed back on the redirect */
	char *nonce;		/* bound to the ID token */
};

int fyai_oauth_pkce_generate(struct fyai_oauth_pkce *p)
	FY_EXPORT;
void fyai_oauth_pkce_cleanup(struct fyai_oauth_pkce *p)
	FY_EXPORT;

/* Where a login has got to. */
enum fyai_oauth_state {
	FYAI_OAUTH_LISTENING = 0,	/* waiting for the browser redirect */
	FYAI_OAUTH_GOT_CODE,		/* code in hand; exchange it */
	FYAI_OAUTH_TIMED_OUT,		/* nobody arrived in time */
	FYAI_OAUTH_BAD_STATE,		/* a redirect with the wrong state */
	FYAI_OAUTH_FAILED,		/* the receiver itself failed */
};

bool fyai_oauth_state_is_terminal(enum fyai_oauth_state st)
	FY_EXPORT;
const char *fyai_oauth_state_string(enum fyai_oauth_state st)
	FY_EXPORT;

struct fyai_oauth_flow;

/* Called once, when the flow reaches a terminal state. */
typedef void (*fyai_oauth_done_cb)(struct fyai_oauth_flow *f, void *user);

struct fyai_oauth_params {
	const char *path;		/* redirect path, e.g. "/auth/callback" */
	const unsigned short *ports;	/* tried in order; first free wins */
	size_t nports;
	const char *state;		/* expected CSRF state; must outlive the flow */
	fyai_event_ms_t timeout_ms;	/* <= 0 for no timeout */
};

/*
 * Arm the loopback receiver on @el and return immediately. @diag takes the
 * errors and can be NULL.
 */
int fyai_oauth_flow_start(struct fyai_diag *diag, struct fyai_event_loop *el,
			  const struct fyai_oauth_params *params,
			  fyai_oauth_done_cb cb, void *user,
			  struct fyai_oauth_flow **flowp)
	FY_EXPORT;

enum fyai_oauth_state fyai_oauth_flow_state(const struct fyai_oauth_flow *f)
	FY_EXPORT;

/* The port actually bound, for building the redirect URI. */
unsigned short fyai_oauth_flow_port(const struct fyai_oauth_flow *f)
	FY_EXPORT;

/* The authorization code, valid once the state is GOT_CODE and until the flow
 * is destroyed. */
const char *fyai_oauth_flow_code(const struct fyai_oauth_flow *f)
	FY_EXPORT;
/* The `iss` of the authorization response (RFC 9207), or NULL. */
const char *fyai_oauth_flow_iss(const struct fyai_oauth_flow *f)
	FY_EXPORT;
const char *fyai_oauth_flow_client_id(const struct fyai_oauth_flow *f)
	FY_EXPORT;
const char *fyai_oauth_flow_error(const struct fyai_oauth_flow *f)
	FY_EXPORT;
/* Validate a pasted callback through the same receiver as a browser redirect. */
void fyai_oauth_flow_redirect(struct fyai_oauth_flow *f, const char *request)
	FY_EXPORT;

/* Tell the browser how the login ended. */
void fyai_oauth_flow_finish(struct fyai_oauth_flow *f, bool ok)
	FY_EXPORT;

void fyai_oauth_flow_destroy(struct fyai_oauth_flow *f)
	FY_EXPORT;

/*
 * Hand @url to @program, which opens it in the browser of the user. Best
 * effort: a failure is not fatal.
 */
void fyai_oauth_open_browser(const char *program, const char *url)
	FY_EXPORT;

/* Percent-decoded value of @key in the query string of an HTTP request line. */
char *fyai_oauth_query_value(const char *request, const char *key)
	FY_EXPORT;

#endif
