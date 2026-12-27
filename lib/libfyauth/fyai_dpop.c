/*
 * fyai_dpop.c - DPoP proofs (RFC 9449)
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>

#include <openssl/sha.h>

#include "fyai_base64.h"
#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_json.h"

char *fyai_dpop_proof(EVP_PKEY *key, const char *method, const char *url,
		      const char *token, const char *nonce)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	unsigned char md[SHA256_DIGEST_LENGTH];
	fy_generic claims;
	const char *header, *json;
	char *jwk, *id, *htu = NULL, *ath = NULL, *out = NULL;

	gb = fy_generic_builder_create(&cfg);
	jwk = fyai_jose_jwk(key);
	id = fyai_jose_id();
	htu = strndup(url, strcspn(url, "?#"));
	if (!gb || !jwk || !id || !htu)
		goto done;
	header = fy_sprintfa("{\"typ\":\"dpop+jwt\",\"alg\":\"ES256\","
			     "\"jwk\":%s}", jwk);
	claims = fy_mapping(gb, "jti", fy_value(gb, id),
			    "htm", fy_value(gb, method),
			    "htu", fy_value(gb, htu),
			    "iat", (long long)time(NULL));
	if (token && *token) {
		SHA256((const unsigned char *)token, strlen(token), md);
		ath = fyai_base64url_encode(md, sizeof(md));
		if (!ath)
			goto done;
		claims = fy_assoc(gb, claims, "ath", fy_value(gb, ath));
	}
	if (nonce && *nonce)
		claims = fy_assoc(gb, claims, "nonce", fy_value(gb, nonce));
	json = fyut_emit_json_string(gb, claims);
	if (json)
		out = fyai_jose_sign(key, header, json);
done:
	free(jwk);
	free(id);
	free(htu);
	free(ath);
	if (gb)
		fy_generic_builder_destroy(gb);
	return out;
}

/* Keep the nonce that a header line gives, in @noncep. */
void fyai_dpop_nonce_header(char **noncep, const char *line, size_t len)
{
	static const char key[] = "dpop-nonce:";
	const char *p, *end;
	char *nonce;

	if (len < sizeof(key) - 1 || strncasecmp(line, key, sizeof(key) - 1))
		return;
	p = line + sizeof(key) - 1;
	end = line + len;
	while (p < end && isspace((unsigned char)*p))
		p++;
	while (end > p && isspace((unsigned char)end[-1]))
		end--;
	nonce = strndup(p, (size_t)(end - p));
	if (!nonce)
		return;
	free(*noncep);
	*noncep = nonce;
}
