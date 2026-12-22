/*
 * fyai_jose.c - keys and signed JSON Web Tokens of an OAuth client
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ecdsa.h>
#include <openssl/pem.h>
#include <openssl/rand.h>

#include "fyai_auth_util.h"
#include "fyai_jose.h"

/* The bytes of one coordinate, and of one half of a signature, of P-256. */
#define JOSE_P256_LEN	32

EVP_PKEY *fyai_jose_key_new(void)
{
	return EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
}

EVP_PKEY *fyai_jose_key_load(const char *pem)
{
	EVP_PKEY *key;
	BIO *bio;

	bio = BIO_new_mem_buf(pem, -1);
	if (!bio)
		return NULL;
	/* An empty password: an encrypted key fails and does not prompt. */
	key = PEM_read_bio_PrivateKey(bio, NULL, NULL, (void *)"");
	BIO_free(bio);
	return key;
}

char *fyai_jose_key_pem(EVP_PKEY *key)
{
	char *data, *out = NULL;
	long len;
	BIO *bio;

	bio = BIO_new(BIO_s_mem());
	if (!bio)
		return NULL;
	if (PEM_write_bio_PrivateKey(bio, key, NULL, NULL, 0, NULL, NULL)) {
		len = BIO_get_mem_data(bio, &data);
		out = len > 0 ? strndup(data, (size_t)len) : NULL;
	}
	BIO_free(bio);
	return out;
}

const char *fyai_jose_alg(EVP_PKEY *key)
{
	char group[32];
	size_t len = 0;

	if (EVP_PKEY_is_a(key, "RSA"))
		return "RS256";
	if (EVP_PKEY_is_a(key, "EC") &&
	    EVP_PKEY_get_utf8_string_param(key, OSSL_PKEY_PARAM_GROUP_NAME,
					   group, sizeof(group), &len) &&
	    (!strcmp(group, "prime256v1") || !strcmp(group, "P-256")))
		return "ES256";
	return NULL;
}

/* The coordinate @name of the public point of @key, as base64url. */
static char *jose_coordinate(EVP_PKEY *key, const char *name)
{
	unsigned char bytes[JOSE_P256_LEN];
	BIGNUM *bn = NULL;
	char *out = NULL;

	if (EVP_PKEY_get_bn_param(key, name, &bn) &&
	    BN_bn2binpad(bn, bytes, sizeof(bytes)) == sizeof(bytes))
		out = fyai_base64url_encode(bytes, sizeof(bytes));
	BN_free(bn);
	return out;
}

char *fyai_jose_jwk(EVP_PKEY *key)
{
	const char *alg = fyai_jose_alg(key);
	char *x, *y, *out = NULL;

	if (!alg || strcmp(alg, "ES256"))
		return NULL;
	x = jose_coordinate(key, OSSL_PKEY_PARAM_EC_PUB_X);
	y = jose_coordinate(key, OSSL_PKEY_PARAM_EC_PUB_Y);
	/* Base64url has no character that JSON escapes. */
	if (x && y && asprintf(&out, "{\"kty\":\"EC\",\"crv\":\"P-256\","
			       "\"x\":\"%s\",\"y\":\"%s\"}", x, y) < 0)
		out = NULL;
	free(x);
	free(y);
	return out;
}

/*
 * The signature of @data. OpenSSL gives an ECDSA signature as DER; a JWS
 * holds the two integers side by side.
 */
static int jose_signature(EVP_PKEY *key, const char *data,
			  unsigned char *out, size_t size, size_t *lenp)
{
	const unsigned char *p;
	EVP_MD_CTX *md;
	ECDSA_SIG *sig = NULL;
	unsigned char der[1024];
	size_t derlen = sizeof(der);
	const BIGNUM *r, *s;
	int rc = -1;

	md = EVP_MD_CTX_new();
	if (!md || EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, key) != 1 ||
	    EVP_DigestSign(md, der, &derlen, (const unsigned char *)data,
			   strlen(data)) != 1)
		goto out;
	if (EVP_PKEY_is_a(key, "RSA")) {
		if (derlen > size)
			goto out;
		memcpy(out, der, derlen);
		*lenp = derlen;
		rc = 0;
		goto out;
	}
	p = der;
	sig = d2i_ECDSA_SIG(NULL, &p, (long)derlen);
	if (!sig || size < 2 * JOSE_P256_LEN)
		goto out;
	ECDSA_SIG_get0(sig, &r, &s);
	if (BN_bn2binpad(r, out, JOSE_P256_LEN) != JOSE_P256_LEN ||
	    BN_bn2binpad(s, out + JOSE_P256_LEN, JOSE_P256_LEN) !=
	    JOSE_P256_LEN)
		goto out;
	*lenp = 2 * JOSE_P256_LEN;
	rc = 0;
out:
	ECDSA_SIG_free(sig);
	EVP_MD_CTX_free(md);
	return rc;
}

char *fyai_jose_sign(EVP_PKEY *key, const char *header, const char *claims)
{
	unsigned char sig[1024];
	char *h, *c, *s = NULL, *input = NULL, *out = NULL;
	size_t len = 0;

	h = fyai_base64url_encode((const unsigned char *)header,
				  strlen(header));
	c = fyai_base64url_encode((const unsigned char *)claims,
				  strlen(claims));
	if (!h || !c || asprintf(&input, "%s.%s", h, c) < 0) {
		input = NULL;
		goto done;
	}
	if (jose_signature(key, input, sig, sizeof(sig), &len))
		goto done;
	s = fyai_base64url_encode(sig, len);
	if (s && asprintf(&out, "%s.%s", input, s) < 0)
		out = NULL;
done:
	free(h);
	free(c);
	free(s);
	free(input);
	return out;
}

char *fyai_jose_id(void)
{
	unsigned char bytes[16];

	if (RAND_bytes(bytes, sizeof(bytes)) != 1)
		return NULL;
	return fyai_base64url_encode(bytes, sizeof(bytes));
}
