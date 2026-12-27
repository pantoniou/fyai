/*
 * fyai_mcp_oauth_spec.h - what a refresh of an MCP token needs and gives
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_OAUTH_SPEC_H
#define FYAI_MCP_OAUTH_SPEC_H

#include <stdbool.h>
#include <time.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_mcp_oauth_refresh;

enum fyai_mcp_oauth_client_auth {
	FYAI_MCP_CLIENT_NONE,
	FYAI_MCP_CLIENT_POST,	/* client_secret in the body */
	FYAI_MCP_CLIENT_BASIC,	/* HTTP basic */
	FYAI_MCP_CLIENT_KEY,	/* private_key_jwt */
};

/* The token_endpoint_auth_method of @auth. */
const char *fyai_mcp_oauth_client_auth_name(enum fyai_mcp_oauth_client_auth auth)
	FY_EXPORT;

/* What a refresh needs. The request copies every string. */
struct fyai_mcp_oauth_spec {
	const char *server;		/* names the record of the store */
	const char *issuer;
	const char *resource;
	const char *token_endpoint;
	const char *client_id;
	const char *client_secret;	/* sent to the endpoint; NULL for none */
	const char *store_secret;	/* kept in the record; "" when configured */
	const char *scopes;
	const char *access_token;	/* in memory: the token that was refused */
	const char *refresh_token;	/* in memory, replaced by the stored one */
	enum fyai_mcp_oauth_client_auth auth;
	long timeout;			/* seconds */
	const char *client_key;		/* PEM of private_key_jwt, or NULL */
	const char *dpop_key;		/* PEM of the DPoP key, or NULL */
	const char *dpop_nonce;		/* the server asked for, or NULL */
	bool dpop_token;		/* the token is bound to that key */
};

enum fyai_mcp_oauth_outcome {
	FYAI_MCP_OAUTH_REFRESHED,	/* the endpoint gave new tokens */
	FYAI_MCP_OAUTH_ADOPTED,		/* another process had renewed them */
	FYAI_MCP_OAUTH_FAILED,
	FYAI_MCP_OAUTH_CANCELLED,
};

/*
 * The tokens are valid during the call only; the request clears them after it.
 * @message, for FAILED, names the cause.
 */
struct fyai_mcp_oauth_result {
	enum fyai_mcp_oauth_outcome outcome;
	const char *access_token;
	const char *refresh_token;
	time_t expires_at;
	const char *message;
};

typedef void (*fyai_mcp_oauth_done_fn)(struct fyai_mcp_oauth_refresh *request,
				       const struct fyai_mcp_oauth_result *result,
				       void *userdata);

#endif
