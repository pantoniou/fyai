/* SPDX-License-Identifier: MIT */
/* Signed tokens and DPoP proofs. */
#include <stdlib.h>
#include <string.h>

#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_jws_test.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(jose, signature_verifies, jose_signature_test)
FYAI_TEST_ENTRY(jose, dpop_proof_claims, jose_dpop_test)

int jose_signature_test(void)
{
	EVP_PKEY *key = fyai_jose_key_new(), *back, *other;
	char *pem, *jwt, *jwk;

	FYAI_TCHECK(key);
	FYAI_TCHECK(!strcmp(fyai_jose_alg(key), "ES256"));
	/* The stored form of a key loads again, and signs as the key does. */
	pem = fyai_jose_key_pem(key);
	FYAI_TCHECK(pem);
	back = fyai_jose_key_load(pem);
	FYAI_TCHECK(back);
	jwt = fyai_jose_sign(back, "{\"alg\":\"ES256\"}", "{\"a\":1}");
	FYAI_TCHECK(jwt);
	FYAI_TCHECK(jws_verifies(key, jwt));
	other = fyai_jose_key_new();
	FYAI_TCHECK(!jws_verifies(other, jwt));
	jwk = fyai_jose_jwk(key);
	FYAI_TCHECK(jwk && strstr(jwk, "\"crv\":\"P-256\""));
	FYAI_TCHECK(!strstr(jwk, "\"d\""));
	FYAI_TCHECK(!fyai_jose_key_load("not a key"));
	free(pem);
	free(jwt);
	free(jwk);
	EVP_PKEY_free(key);
	EVP_PKEY_free(back);
	EVP_PKEY_free(other);
	return 0;
}

int jose_dpop_test(void)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	EVP_PKEY *key = fyai_jose_key_new();
	fy_generic head, claims;
	char *one, *two;

	FYAI_TCHECK(gb && key);
	one = fyai_dpop_proof(key, "POST", "https://h/mcp?x=1#y", "abc", "n1");
	two = fyai_dpop_proof(key, "POST", "https://h/mcp", NULL, NULL);
	FYAI_TCHECK(one && two);
	FYAI_TCHECK(jws_verifies(key, one));
	head = jws_part(gb, one, 0);
	FYAI_TCHECK(fy_equal(fy_get(head, "typ"), "dpop+jwt"));
	FYAI_TCHECK(fy_is_mapping(fy_get(head, "jwk")));
	claims = jws_part(gb, one, 1);
	FYAI_TCHECK(fy_equal(fy_get(claims, "htm"), "POST"));
	FYAI_TCHECK(fy_equal(fy_get(claims, "htu"), "https://h/mcp"));
	FYAI_TCHECK(fy_equal(fy_get(claims, "nonce"), "n1"));
	/* SHA-256 of "abc". */
	FYAI_TCHECK(fy_equal(fy_get(claims, "ath"),
			     "ungWv48Bz-pBQUDeXa4iI7ADYaOWF3qctBD_YfIAFa0"));
	/* No token and no nonce give neither claim, and a new jti. */
	head = jws_part(gb, two, 1);
	FYAI_TCHECK(fy_is_invalid(fy_get(head, "ath", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(head, "nonce", fy_invalid)));
	FYAI_TCHECK(!fy_equal(fy_get(head, "jti"), fy_get(claims, "jti")));
	free(one);
	free(two);
	EVP_PKEY_free(key);
	fy_generic_builder_destroy(gb);
	return 0;
}
