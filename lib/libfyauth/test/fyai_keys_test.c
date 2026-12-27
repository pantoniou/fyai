/* SPDX-License-Identifier: MIT */
/* Key types, key files, DPoP nonces and the names of client authentication. */
#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include "fyai_base64.h"
#include "fyai_dpop.h"
#include "fyai_jose.h"
#include "fyai_jws_test.h"
#include "fyai_mcp_oauth_spec.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(jose, rsa_signs_rs256, jose_rsa_test)
FYAI_TEST_ENTRY(jose, other_keys_refused, jose_other_keys_test)
FYAI_TEST_ENTRY(jose, key_files_refused, jose_key_files_test)
FYAI_TEST_ENTRY(jose, random_id, jose_id_test)
FYAI_TEST_ENTRY(jose, dpop_refuses_and_strips, jose_dpop_edges_test)
FYAI_TEST_ENTRY(jose, dpop_nonce_header, jose_dpop_nonce_test)
FYAI_TEST_ENTRY(mcp_oauth_spec, client_auth_names, mcp_oauth_auth_names_test)

/* Whether the RS256 signature of @jwt is that of @key. */
static bool rsa_verifies(EVP_PKEY *key, const char *jwt)
{
	const char *dot = strrchr(jwt, '.');
	unsigned char *sig;
	EVP_MD_CTX *md;
	size_t len = 0;
	bool ok;

	FYAI_TCHECK(dot);
	sig = fyai_base64url_decode(dot + 1, &len);
	md = EVP_MD_CTX_new();
	FYAI_TCHECK(sig && md);
	ok = EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, key) == 1 &&
	     EVP_DigestVerify(md, sig, len, (const unsigned char *)jwt,
			      (size_t)(dot - jwt)) == 1;
	EVP_MD_CTX_free(md);
	free(sig);
	return ok;
}

int jose_rsa_test(void)
{
	EVP_PKEY *key = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)2048);
	EVP_PKEY *back;
	char *pem, *jwt, *jwk;

	FYAI_TCHECK(key);
	FYAI_TCHECK(!strcmp(fyai_jose_alg(key), "RS256"));
	/* Only an elliptic key has a public JWK here. */
	jwk = fyai_jose_jwk(key);
	FYAI_TCHECK(!jwk);
	pem = fyai_jose_key_pem(key);
	FYAI_TCHECK(pem && strstr(pem, "PRIVATE KEY"));
	back = fyai_jose_key_load(pem);
	FYAI_TCHECK(back);
	jwt = fyai_jose_sign(back, "{\"alg\":\"RS256\"}", "{\"a\":1}");
	FYAI_TCHECK(jwt && rsa_verifies(key, jwt));
	/* The signing input is the base64url of both documents. */
	FYAI_TCHECK(!strncmp(jwt, "eyJhbGciOiJSUzI1NiJ9.eyJhIjoxfQ.",
			     strlen("eyJhbGciOiJSUzI1NiJ9.eyJhIjoxfQ.")));
	free(pem);
	free(jwt);
	EVP_PKEY_free(key);
	EVP_PKEY_free(back);
	return 0;
}

int jose_other_keys_test(void)
{
	EVP_PKEY *p384 = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-384");
	EVP_PKEY *ed = EVP_PKEY_Q_keygen(NULL, NULL, "ED25519");
	char *jwk, *jwt;

	FYAI_TCHECK(p384 && ed);
	FYAI_TCHECK(!fyai_jose_alg(p384));
	FYAI_TCHECK(!fyai_jose_alg(ed));
	jwk = fyai_jose_jwk(p384);
	FYAI_TCHECK(!jwk);
	jwk = fyai_jose_jwk(ed);
	FYAI_TCHECK(!jwk);
	jwt = fyai_jose_sign(ed, "{}", "{}");
	FYAI_TCHECK(!jwt);
	EVP_PKEY_free(p384);
	EVP_PKEY_free(ed);
	return 0;
}

int jose_key_files_test(void)
{
	EVP_PKEY *key = fyai_jose_key_new(), *back;
	BIO *bio = BIO_new(BIO_s_mem());
	char *data, *pem;
	long len;
	int rc;

	FYAI_TCHECK(key && bio);
	/* A public key is not a private key. */
	rc = PEM_write_bio_PUBKEY(bio, key);
	FYAI_TCHECK(rc == 1);
	len = BIO_get_mem_data(bio, &data);
	pem = strndup(data, (size_t)len);
	FYAI_TCHECK(pem);
	back = fyai_jose_key_load(pem);
	FYAI_TCHECK(!back);
	free(pem);
	/* An encrypted key fails and asks nobody for a password. */
	(void)BIO_reset(bio);
	rc = PEM_write_bio_PrivateKey(bio, key, EVP_aes_256_cbc(),
				      (const unsigned char *)"pw", 2, NULL,
				      NULL);
	FYAI_TCHECK(rc == 1);
	len = BIO_get_mem_data(bio, &data);
	pem = strndup(data, (size_t)len);
	FYAI_TCHECK(pem && strstr(pem, "ENCRYPTED"));
	back = fyai_jose_key_load(pem);
	FYAI_TCHECK(!back);
	back = fyai_jose_key_load("");
	FYAI_TCHECK(!back);
	free(pem);
	BIO_free(bio);
	EVP_PKEY_free(key);
	return 0;
}

int jose_id_test(void)
{
	char *a = fyai_jose_id(), *b = fyai_jose_id();
	unsigned char *raw;
	size_t len = 0;

	FYAI_TCHECK(a && b && strcmp(a, b));
	FYAI_TCHECK(strlen(a) == 22 && !strpbrk(a, "+/="));
	raw = fyai_base64url_decode(a, &len);
	FYAI_TCHECK(raw && len == 16);
	free(raw);
	free(a);
	free(b);
	return 0;
}

int jose_dpop_edges_test(void)
{
	struct fy_generic_builder *gb = fy_generic_builder_create(NULL);
	EVP_PKEY *key = fyai_jose_key_new();
	EVP_PKEY *rsa = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)2048);
	fy_generic claims;
	char *proof;

	FYAI_TCHECK(gb && key && rsa);
	proof = fyai_dpop_proof(rsa, "GET", "https://h/x", NULL, NULL);
	FYAI_TCHECK(!proof);
	/* A fragment alone is cut too; empty token and nonce add nothing. */
	proof = fyai_dpop_proof(key, "GET", "https://h/x#f?q", "", "");
	FYAI_TCHECK(proof && jws_verifies(key, proof));
	claims = jws_part(gb, proof, 1);
	FYAI_TCHECK(fy_equal(fy_get(claims, "htu"), "https://h/x"));
	FYAI_TCHECK(fy_equal(fy_get(claims, "htm"), "GET"));
	FYAI_TCHECK(fy_is_invalid(fy_get(claims, "ath", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(claims, "nonce", fy_invalid)));
	FYAI_TCHECK(fy_get(claims, "iat", 0LL) > 0);
	free(proof);
	EVP_PKEY_free(key);
	EVP_PKEY_free(rsa);
	fy_generic_builder_destroy(gb);
	return 0;
}

static void nonce_line(char **noncep, const char *line)
{
	fyai_dpop_nonce_header(noncep, line, strlen(line));
}

int jose_dpop_nonce_test(void)
{
	char *nonce = NULL;

	nonce_line(&nonce, "Content-Type: x\r\n");
	nonce_line(&nonce, "DPoP");
	nonce_line(&nonce, "X-DPoP-Nonce: no\r\n");
	FYAI_TCHECK(!nonce);
	nonce_line(&nonce, "DPoP-Nonce:  abc \r\n");
	FYAI_TCHECK(nonce && !strcmp(nonce, "abc"));
	/* The name has no case, and a later nonce replaces the earlier. */
	nonce_line(&nonce, "dpop-nonce:def");
	FYAI_TCHECK(!strcmp(nonce, "def"));
	nonce_line(&nonce, "Date: now\r\n");
	FYAI_TCHECK(!strcmp(nonce, "def"));
	/* Only @len bytes are the line. */
	fyai_dpop_nonce_header(&nonce, "DPoP-Nonce: ghijk", 15);
	FYAI_TCHECK(!strcmp(nonce, "ghi"));
	free(nonce);
	return 0;
}

int mcp_oauth_auth_names_test(void)
{
	FYAI_TCHECK(!strcmp(fyai_mcp_oauth_client_auth_name(FYAI_MCP_CLIENT_NONE),
			    "none"));
	FYAI_TCHECK(!strcmp(fyai_mcp_oauth_client_auth_name(FYAI_MCP_CLIENT_POST),
			    "client_secret_post"));
	FYAI_TCHECK(!strcmp(fyai_mcp_oauth_client_auth_name(FYAI_MCP_CLIENT_BASIC),
			    "client_secret_basic"));
	FYAI_TCHECK(!strcmp(fyai_mcp_oauth_client_auth_name(FYAI_MCP_CLIENT_KEY),
			    "private_key_jwt"));
	return 0;
}
