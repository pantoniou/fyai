/*
 * fyai_mcp_grant.h - the form bodies of the OAuth grants of an MCP server
 *
 * The grants that need no browser (client_credentials, the JWT bearer grant
 * of a workload, and the token exchange of an enterprise) are requests with a
 * form body. fyai_mcp.c sends them; this module writes their parameters.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_GRANT_H
#define FYAI_MCP_GRANT_H

#include <openssl/evp.h>

#include "fyai_buf.h"
#include <libfyaml/libfyaml-util.h>

#define FYAI_GRANT_CLIENT_CREDENTIALS	"client_credentials"
#define FYAI_GRANT_JWT_BEARER \
	"urn:ietf:params:oauth:grant-type:jwt-bearer"
#define FYAI_GRANT_TOKEN_EXCHANGE \
	"urn:ietf:params:oauth:grant-type:token-exchange"
#define FYAI_TOKEN_TYPE_ID_TOKEN \
	"urn:ietf:params:oauth:token-type:id_token"
#define FYAI_TOKEN_TYPE_ID_JAG	"urn:ietf:params:oauth:token-type:id-jag"

/*
 * Add NAME=VALUE to the form in @body, the value encoded. A NULL or empty
 * value adds nothing. 0, or -1.
 */
int fyai_mcp_form_add(struct fyai_buf *body, const char *name,
		      const char *value)
	FY_EXPORT;

/*
 * Add the parameters of private_key_jwt (RFC 7523): an assertion that
 * @client_id signs with @key for the authorization server @audience. It holds
 * for one minute. 0, or -1.
 */
int fyai_mcp_form_assertion(struct fyai_buf *body, EVP_PKEY *key,
			    const char *client_id, const char *audience)
	FY_EXPORT;

#endif
