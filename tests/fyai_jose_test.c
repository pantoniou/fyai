/*
 * fyai_jose_test.c - unit tests for signed tokens, DPoP and form bodies
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/ecdsa.h>

#include "fyai_auth_util.h"
#include "fyai_buf.h"
#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_mcp_grant.h"
#include "fyai_test.h"
#include "utils.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(jose, signature_verifies, jose_signature_test)
FYAI_TEST_ENTRY(jose, dpop_proof_claims, jose_dpop_test)
FYAI_TEST_ENTRY(jose, form_and_assertion, jose_form_test)

/* Whether the signature of the compact JWS @jwt is that of @key. */
static bool jws_verifies(EVP_PKEY *key, const char *jwt)
{
	const char *dot = strrchr(jwt, '.');
	unsigned char *raw, *der = NULL;
	EVP_MD_CTX *md;
	ECDSA_SIG *sig;
	size_t len = 0;
	int derlen;
	bool ok = false;

	if (!dot)
		return false;
	raw = fyai_base64url_decode(dot + 1, &len);
	sig = ECDSA_SIG_new();
	md = EVP_MD_CTX_new();
	if (raw && len == 64 && sig && md &&
	    ECDSA_SIG_set0(sig, BN_bin2bn(raw, 32, NULL),
			   BN_bin2bn(raw + 32, 32, NULL))) {
		derlen = i2d_ECDSA_SIG(sig, &der);
		ok = derlen > 0 &&
		     EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL,
					  key) == 1 &&
		     EVP_DigestVerify(md, der, (size_t)derlen,
				      (const unsigned char *)jwt,
				      (size_t)(dot - jwt)) == 1;
	}
	OPENSSL_free(der);
	ECDSA_SIG_free(sig);
	EVP_MD_CTX_free(md);
	free(raw);
	return ok;
}

/* The header (0) or the claims (1) of @jwt, parsed in @gb. */
static fy_generic jws_part(struct fy_generic_builder *gb, const char *jwt,
			   int part)
{
	const char *p = jwt;
	unsigned char *raw;
	char *text;
	size_t len = 0;
	fy_generic doc = fy_invalid;

	if (part)
		p = strchr(p, '.') + 1;
	text = strndup(p, strcspn(p, "."));
	raw = text ? fyai_base64url_decode(text, &len) : NULL;
	if (raw)
		doc = parse_json_string_size(gb, (const char *)raw, len);
	free(raw);
	free(text);
	return doc;
}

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

int jose_form_test(void)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	EVP_PKEY *key = fyai_jose_key_new();
	struct fyai_buf body = { 0 };
	fy_generic claims;
	const char *jwt;

	FYAI_TCHECK(gb && key);
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "a", "x y&z"));
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "none", NULL));
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "empty", ""));
	FYAI_TCHECK(!fyai_mcp_form_add(&body, "b", "2"));
	FYAI_TCHECK(!strcmp(body.data, "a=x%20y%26z&b=2"));
	FYAI_TCHECK(!fyai_mcp_form_assertion(&body, key, "me", "https://as"));
	jwt = strstr(body.data, "client_assertion=");
	FYAI_TCHECK(jwt);
	jwt += strlen("client_assertion=");
	FYAI_TCHECK(jws_verifies(key, jwt));
	claims = jws_part(gb, jwt, 1);
	FYAI_TCHECK(fy_equal(fy_get(claims, "iss"), "me"));
	FYAI_TCHECK(fy_equal(fy_get(claims, "sub"), "me"));
	FYAI_TCHECK(fy_equal(fy_get(claims, "aud"), "https://as"));
	FYAI_TCHECK(fy_get(claims, "exp", 0LL) > fy_get(claims, "iat", 0LL));
	fyai_buf_free(&body);
	EVP_PKEY_free(key);
	fy_generic_builder_destroy(gb);
	return 0;
}
