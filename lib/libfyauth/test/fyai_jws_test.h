/* SPDX-License-Identifier: MIT */
/* Read back a signed token, for the tests that make one. */
#ifndef FYAI_JWS_TEST_H
#define FYAI_JWS_TEST_H

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bn.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>

#include "fyai_base64.h"
#include "fyai_json.h"

/* Whether the signature of the compact JWS @jwt is that of @key. */
static inline bool jws_verifies(EVP_PKEY *key, const char *jwt)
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
static inline fy_generic jws_part(struct fy_generic_builder *gb, const char *jwt,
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
		doc = fyut_parse_json_string_size(gb, (const char *)raw, len);
	free(raw);
	free(text);
	return doc;
}

#endif
