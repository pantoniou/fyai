/*
 * fyai_mcp_grant.c - the form bodies of the OAuth grants of an MCP server
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <curl/curl.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_jose.h"
#include "fyai_json.h"
#include "fyai_mcp_grant.h"

#define GRANT_ASSERTION_LIFETIME	60
#define GRANT_ASSERTION_TYPE \
	"urn:ietf:params:oauth:client-assertion-type:jwt-bearer"

int fyai_mcp_form_add(struct fyai_buf *body, const char *name,
		      const char *value)
{
	char *encoded;
	int rc;

	if (!value || !*value)
		return 0;
	encoded = curl_easy_escape(NULL, value, 0);
	if (!encoded)
		return -1;
	rc = fyai_buf_appendf(body, "%s%s=%s", body->len ? "&" : "", name,
			      encoded);
	curl_free(encoded);
	return rc;
}

int fyai_mcp_form_assertion(struct fyai_buf *body, EVP_PKEY *key,
			    const char *client_id, const char *audience)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	const char *alg, *json;
	long long now = (long long)time(NULL);
	char *id, *jwt = NULL;
	fy_generic claims;
	int rc = -1;
	const char *header;

	gb = fy_generic_builder_create(&cfg);
	id = fyai_jose_id();
	alg = fyai_jose_alg(key);
	if (!gb || !id || !alg)
		goto out;
	claims = fy_mapping(gb, "iss", fy_value(gb, client_id),
			    "sub", fy_value(gb, client_id),
			    "aud", fy_value(gb, audience),
			    "jti", fy_value(gb, id), "iat", now,
			    "exp", now + GRANT_ASSERTION_LIFETIME);
	json = fyut_emit_json_string(gb, claims);
	if (!json)
		goto out;
	header = fyut_emit_json_string(gb, fy_mapping(gb, "typ", "JWT",
						      "alg", fy_value(gb, alg)));
	if (!header)
		goto out;
	jwt = fyai_jose_sign(key, header, json);
	if (!jwt ||
	    fyai_mcp_form_add(body, "client_assertion_type",
			      GRANT_ASSERTION_TYPE) ||
	    fyai_mcp_form_add(body, "client_assertion", jwt))
		goto out;
	rc = 0;
out:
	free(id);
	free(jwt);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc;
}
