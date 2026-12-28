/* SPDX-License-Identifier: MIT */
/* Verification of an ID token. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include "fyai_base64.h"
#include "fyai_idtoken.h"
#include "fyai_json.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

#define TEST_ISSUER "https://auth.openai.com"

FYAI_TEST_ENTRY(auth, id_token_signature, auth_id_token_signature)
FYAI_TEST_ENTRY(auth, id_token_claims, auth_id_token_claims)
FYAI_TEST_ENTRY(auth, id_token_shape, auth_id_token_shape)
FYAI_TEST_ENTRY(auth, id_token_key_choice, auth_id_token_key_choice)

struct token_fixture {
	struct fy_generic_builder *gb;
	EVP_PKEY *key;
	fy_generic jwks;
	fy_generic claims;
};

static char *bn_encoded(BIGNUM *bn)
{
	unsigned char bytes[512];
	int len;

	len = BN_num_bytes(bn);
	FYAI_TCHECK(len > 0 && (size_t)len <= sizeof(bytes));
	BN_bn2bin(bn, bytes);
	return fyai_base64url_encode(bytes, (size_t)len);
}

static void fixture_open(struct token_fixture *f)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	EVP_PKEY_CTX *keyctx;
	BIGNUM *n = NULL, *e = NULL;
	char *modulus, *exponent;
	fy_generic key;
	int rc;

	memset(f, 0, sizeof(*f));
	f->gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(f->gb);
	keyctx = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
	FYAI_TCHECK(keyctx);
	rc = EVP_PKEY_keygen_init(keyctx);
	FYAI_TCHECK(rc == 1);
	rc = EVP_PKEY_CTX_set_rsa_keygen_bits(keyctx, 2048);
	FYAI_TCHECK(rc == 1);
	rc = EVP_PKEY_generate(keyctx, &f->key);
	FYAI_TCHECK(rc == 1);
	EVP_PKEY_CTX_free(keyctx);
	rc = EVP_PKEY_get_bn_param(f->key, OSSL_PKEY_PARAM_RSA_N, &n);
	FYAI_TCHECK(rc == 1);
	rc = EVP_PKEY_get_bn_param(f->key, OSSL_PKEY_PARAM_RSA_E, &e);
	FYAI_TCHECK(rc == 1);
	modulus = bn_encoded(n);
	exponent = bn_encoded(e);
	FYAI_TCHECK(modulus && exponent);
	key = fy_mapping(f->gb, "kty", "RSA", "kid", "test-key", "alg", "RS256",
			 "use", "sig", "n", fy_value(f->gb, modulus),
			 "e", fy_value(f->gb, exponent));
	f->jwks = fy_mapping(f->gb, "keys", fy_sequence(f->gb, key));
	free(modulus);
	free(exponent);
	BN_free(n);
	BN_free(e);
	f->claims = fy_mapping(f->gb, "iss", "https://auth.openai.com",
		"aud", "oaiapp_fyai", "sub", "user-test", "nonce", "nonce-test",
		"iat", 1000LL, "exp", 2000LL);
}

static void fixture_close(struct token_fixture *f)
{
	EVP_PKEY_free(f->key);
	fy_generic_builder_destroy(f->gb);
}

static char *sign_token(struct token_fixture *f, fy_generic claims, const char *alg)
{
	EVP_MD_CTX *md;
	const char *json;
	char *header, *payload, *unsigned_token, *encoded, *token;
	unsigned char signature[512];
	size_t len = sizeof(signature);
	int rc;

	json = fyut_emit_json_string(f->gb, fy_mapping(f->gb, "alg", alg, "kid", "test-key"));
	header = fyai_base64url_encode((const unsigned char *)json, strlen(json));
	json = fyut_emit_json_string(f->gb, claims);
	payload = fyai_base64url_encode((const unsigned char *)json, strlen(json));
	rc = asprintf(&unsigned_token, "%s.%s", header, payload);
	FYAI_TCHECK(rc >= 0);
	free(header);
	free(payload);
	md = EVP_MD_CTX_new();
	FYAI_TCHECK(md);
	rc = EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, f->key);
	FYAI_TCHECK(rc == 1);
	rc = EVP_DigestSign(md, signature, &len,
		(const unsigned char *)unsigned_token, strlen(unsigned_token));
	FYAI_TCHECK(rc == 1);
	EVP_MD_CTX_free(md);
	encoded = fyai_base64url_encode(signature, len);
	rc = asprintf(&token, "%s.%s", unsigned_token, encoded);
	FYAI_TCHECK(rc >= 0);
	free(unsigned_token);
	free(encoded);
	return token;
}

static fy_generic verify(struct token_fixture *f, const char *token,
			 fy_generic jwks, const char *client, const char *nonce,
			 const char *subject)
{
	return fyai_auth_verify_id_token(f->gb, token, jwks, TEST_ISSUER, client, nonce, subject, 1500);
}

int auth_id_token_signature(void)
{
	struct token_fixture f;
	fy_generic result;
	char *token;
	char *signature;

	fixture_open(&f);
	token = sign_token(&f, f.claims, "RS256");
	result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", NULL);
	FYAI_TCHECK(fy_equal(fy_get(result, "sub", ""), "user-test"));
	signature = strrchr(token, '.') + 1;
	signature[0] = signature[0] == 'A' ? 'B' : 'A';
	result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", NULL);
	FYAI_TCHECK(fy_is_invalid(result));
	free(token);
	token = sign_token(&f, f.claims, "none");
	result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", NULL);
	FYAI_TCHECK(fy_is_invalid(result));
	free(token);
	token = sign_token(&f, f.claims, "RS256");
	result = verify(&f, token, fy_mapping(f.gb, "keys", fy_seq_empty),
		"oaiapp_fyai", "nonce-test", NULL);
	FYAI_TCHECK(fy_is_invalid(result));
	free(token);
	fixture_close(&f);
	return 0;
}

/* A token of @header and @claims, as they stand, signed by the fixture key. */
static char *sign_parts(struct token_fixture *f, const char *header,
			const char *claims)
{
	EVP_MD_CTX *md = EVP_MD_CTX_new();
	unsigned char signature[512];
	size_t len = sizeof(signature);
	char *h, *c, *input, *s, *token;
	int rc;

	h = fyai_base64url_encode((const unsigned char *)header, strlen(header));
	c = fyai_base64url_encode((const unsigned char *)claims, strlen(claims));
	FYAI_TCHECK(md && h && c);
	rc = asprintf(&input, "%s.%s", h, c);
	FYAI_TCHECK(rc >= 0);
	rc = EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, f->key);
	FYAI_TCHECK(rc == 1);
	rc = EVP_DigestSign(md, signature, &len, (const unsigned char *)input,
			    strlen(input));
	FYAI_TCHECK(rc == 1);
	s = fyai_base64url_encode(signature, len);
	rc = asprintf(&token, "%s.%s", input, s);
	FYAI_TCHECK(rc >= 0);
	EVP_MD_CTX_free(md);
	free(h);
	free(c);
	free(input);
	free(s);
	return token;
}

#define GOOD_HEADER "{\"alg\":\"RS256\",\"kid\":\"test-key\"}"
#define BASE_CLAIMS "\"iss\":\"" TEST_ISSUER "\",\"sub\":\"u\""
#define GOOD_CLAIMS "{" BASE_CLAIMS ",\"aud\":\"c\",\"iat\":1000,\"exp\":2000}"

static bool parts_accepted(struct token_fixture *f, const char *header,
			   const char *claims)
{
	char *token = sign_parts(f, header, claims);
	bool ok = fy_is_valid(verify(f, token, f->jwks, "c", NULL, NULL));

	free(token);
	return ok;
}

int auth_id_token_shape(void)
{
	const char *const bad_tokens[] = {
		"", "a", "a.b", "a.b.c.d", "..", "!!.!!.!!", "eyJ9.e30.AA",
	};
	const char *const bad_headers[] = {
		"[1]",
		"{\"alg\":\"RS256\"}",
		"{\"alg\":\"RS256\",\"kid\":\"\"}",
		"{\"alg\":\"HS256\",\"kid\":\"test-key\"}",
		"{\"alg\":\"RS256\",\"kid\":\"test-key\",\"crit\":[\"x\"]}",
		"{\"alg\":\"RS256\",\"kid\":\"other\"}",
	};
	const char *const bad_claims[] = {
		"[1]",
		"{" BASE_CLAIMS ",\"iat\":1000,\"exp\":2000}",
		"{" BASE_CLAIMS ",\"aud\":7,\"iat\":1000,\"exp\":2000}",
		"{" BASE_CLAIMS ",\"aud\":[\"x\"],\"iat\":1000,\"exp\":2000}",
		"{" BASE_CLAIMS ",\"aud\":\"c\",\"iat\":1000}",
		"{" BASE_CLAIMS ",\"aud\":\"c\",\"exp\":2000}",
		"{" BASE_CLAIMS ",\"aud\":\"c\",\"iat\":0,\"exp\":2000}",
	};
	struct token_fixture f;
	fy_generic r;
	char *token, *big;
	size_t i;

	fixture_open(&f);
	FYAI_TCHECK(parts_accepted(&f, GOOD_HEADER, GOOD_CLAIMS));
	for (i = 0; i < sizeof(bad_headers) / sizeof(bad_headers[0]); i++)
		FYAI_TCHECK(!parts_accepted(&f, bad_headers[i], GOOD_CLAIMS));
	for (i = 0; i < sizeof(bad_claims) / sizeof(bad_claims[0]); i++)
		FYAI_TCHECK(!parts_accepted(&f, GOOD_HEADER, bad_claims[i]));
	for (i = 0; i < sizeof(bad_tokens) / sizeof(bad_tokens[0]); i++) {
		r = verify(&f, bad_tokens[i], f.jwks, "c", NULL, NULL);
		FYAI_TCHECK(fy_is_invalid(r));
	}
	/* The token, the issuer and the client must be given. */
	token = sign_parts(&f, GOOD_HEADER, GOOD_CLAIMS);
	r = verify(&f, NULL, f.jwks, "c", NULL, NULL);
	FYAI_TCHECK(fy_is_invalid(r));
	r = fyai_auth_verify_id_token(f.gb, token, f.jwks, "", "c", NULL, NULL,
				      1500);
	FYAI_TCHECK(fy_is_invalid(r));
	r = verify(&f, token, f.jwks, "", NULL, NULL);
	FYAI_TCHECK(fy_is_invalid(r));
	free(token);
	big = malloc(70000);
	FYAI_TCHECK(big);
	memset(big, 'a', 69999);
	big[69999] = '\0';
	big[100] = big[200] = '.';
	r = verify(&f, big, f.jwks, "c", NULL, NULL);
	FYAI_TCHECK(fy_is_invalid(r));
	free(big);
	fixture_close(&f);
	return 0;
}

int auth_id_token_key_choice(void)
{
	struct token_fixture f;
	fy_generic good, jwks, changes, change, key, value, jwk, r;
	char *token;

	fixture_open(&f);
	token = sign_parts(&f, GOOD_HEADER, GOOD_CLAIMS);
	good = fy_get_at(fy_get(f.jwks, "keys"), 0);
	changes = fy_sequence(f.gb,
		fy_mapping(f.gb, "kid", "other"),
		fy_mapping(f.gb, "kty", "EC"),
		fy_mapping(f.gb, "use", "enc"),
		fy_mapping(f.gb, "alg", "RS512"),
		fy_mapping(f.gb, "n", ""),
		fy_mapping(f.gb, "e", ""),
		fy_mapping(f.gb, "n", "AQAB"),		/* too short a key */
		fy_mapping(f.gb, "e", "AQABAQABAQABAQAB"));
	fy_foreach(change, changes) {
		jwk = good;
		fy_foreach_key_value(key, value, change)
			jwk = fy_assoc(f.gb, jwk, key, value);
		jwks = fy_mapping(f.gb, "keys", fy_sequence(f.gb, jwk));
		r = verify(&f, token, jwks, "c", NULL, NULL);
		FYAI_TCHECK(fy_is_invalid(r));
		/* A key that does not match is passed over. */
		jwks = fy_mapping(f.gb, "keys", fy_sequence(f.gb, jwk, good));
		r = verify(&f, token, jwks, "c", NULL, NULL);
		if (fy_not_equal(fy_get(jwk, "kid", ""), "test-key") ||
		    fy_not_equal(fy_get(jwk, "kty", ""), "RSA") ||
		    fy_not_equal(fy_get(jwk, "use", ""), "sig") ||
		    fy_not_equal(fy_get(jwk, "alg", ""), "RS256"))
			FYAI_TCHECK(fy_is_valid(r));
	}
	r = verify(&f, token, fy_mapping(f.gb, "keys", "no"), "c", NULL, NULL);
	FYAI_TCHECK(fy_is_invalid(r));
	free(token);
	fixture_close(&f);
	return 0;
}

int auth_id_token_claims(void)
{
	struct token_fixture f;
	fy_generic claims, result, change;
	fy_generic cases, key, value;
	char *token;

	fixture_open(&f);
	cases = fy_sequence(f.gb,
		fy_mapping(f.gb, "iss", "https://attacker.invalid"),
		fy_mapping(f.gb, "aud", "another-client"),
		fy_mapping(f.gb, "exp", 1500LL),
		fy_mapping(f.gb, "iat", 1510LL),
		fy_mapping(f.gb, "nbf", 1510LL),
		fy_mapping(f.gb, "nonce", "wrong-nonce"),
		fy_mapping(f.gb, "sub", ""),
		fy_mapping(f.gb, "azp", "another-client"),
		/* more than one audience and no "azp" */
		fy_mapping(f.gb, "aud",
			   fy_sequence(f.gb, "other", "oaiapp_fyai")));
	fy_foreach(change, cases) {
		claims = f.claims;
		fy_foreach_key_value(key, value, change)
			claims = fy_assoc(f.gb, claims, key, value);
		token = sign_token(&f, claims, "RS256");
		result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", NULL);
		FYAI_TCHECK(fy_is_invalid(result));
		free(token);
	}
	token = sign_token(&f, f.claims, "RS256");
	result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", "another-user");
	FYAI_TCHECK(fy_is_invalid(result));
	result = verify(&f, token, f.jwks, "oaiapp_fyai", NULL, "user-test");
	FYAI_TCHECK(fy_is_valid(result));
	free(token);
	claims = fy_assoc(f.gb, f.claims, "aud", fy_sequence(f.gb, "other", "oaiapp_fyai"),
		"azp", "oaiapp_fyai");
	token = sign_token(&f, claims, "RS256");
	result = verify(&f, token, f.jwks, "oaiapp_fyai", "nonce-test", NULL);
	FYAI_TCHECK(fy_is_valid(result));
	free(token);
	fixture_close(&f);
	return 0;
}
