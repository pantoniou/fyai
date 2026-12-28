/*
 * fyai_idtoken.c - verification of an OpenID Connect ID token
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>

#include <openssl/evp.h>
#include <openssl/core_names.h>
#include <openssl/param_build.h>

#include <libfyaml/libfyaml-util.h>

#include "fyai_base64.h"
#include "fyai_idtoken.h"
#include "fyai_json.h"

static fy_generic auth_jwt_part(struct fy_generic_builder *gb,
				const char *start, size_t len)
{
	char *encoded;
	unsigned char *decoded;
	size_t size;
	fy_generic value;

	encoded = strndup(start, len);
	if (!encoded)
		return fy_invalid;
	decoded = fyai_base64url_decode(encoded, &size);
	free(encoded);
	if (!decoded)
		return fy_invalid;
	value = fyut_parse_json_string_size(gb, (const char *)decoded, size);
	free(decoded);
	return value;
}

static EVP_PKEY *auth_jwk_key(fy_generic jwk)
{
	unsigned char *bytes;
	size_t len;
	BIGNUM *n = NULL, *e = NULL;
	OSSL_PARAM_BLD *builder = NULL;
	OSSL_PARAM *params = NULL;
	EVP_PKEY_CTX *ctx = NULL;
	EVP_PKEY *key = NULL;

	bytes = fyai_base64url_decode(fy_get(jwk, "n", ""), &len);
	if (!bytes || len > 1024) {
		free(bytes);
		goto out;
	}
	n = BN_bin2bn(bytes, (int)len, NULL);
	free(bytes);
	bytes = fyai_base64url_decode(fy_get(jwk, "e", ""), &len);
	if (!bytes || len > 8) {
		free(bytes);
		goto out;
	}
	e = BN_bin2bn(bytes, (int)len, NULL);
	free(bytes);
	if (!n || !e || BN_num_bits(n) < 2048)
		goto out;
	builder = OSSL_PARAM_BLD_new();
	if (!builder ||
	    !OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_N, n) ||
	    !OSSL_PARAM_BLD_push_BN(builder, OSSL_PKEY_PARAM_RSA_E, e))
		goto out;
	params = OSSL_PARAM_BLD_to_param(builder);
	ctx = EVP_PKEY_CTX_new_from_name(NULL, "RSA", NULL);
	if (!params || !ctx || EVP_PKEY_fromdata_init(ctx) <= 0 ||
	    EVP_PKEY_fromdata(ctx, &key, EVP_PKEY_PUBLIC_KEY, params) <= 0) {
		EVP_PKEY_free(key);
		key = NULL;
	}
out:
	EVP_PKEY_CTX_free(ctx);
	OSSL_PARAM_free(params);
	OSSL_PARAM_BLD_free(builder);
	BN_free(n);
	BN_free(e);
	return key;
}

fy_generic fyai_auth_verify_id_token(struct fy_generic_builder *gb,
		const char *token, fy_generic jwks, const char *issuer,
		const char *client_id, const char *nonce, const char *subject, time_t now)
{
	const char *first, *second;
	fy_generic header, claims, keys, jwk, aud, item;
	EVP_PKEY *key = NULL;
	EVP_MD_CTX *md = NULL;
	unsigned char *signature = NULL;
	size_t len;
	bool audience = false;
	int rc;

	if (fy_str_empty(token) || fy_str_empty(issuer) || fy_str_empty(client_id) || strlen(token) > 65536)
		return fy_invalid;
	first = strchr(token, '.');
	second = first ? strchr(first + 1, '.') : NULL;
	if (!second || strchr(second + 1, '.'))
		return fy_invalid;
	header = auth_jwt_part(gb, token, (size_t)(first - token));
	claims = auth_jwt_part(gb, first + 1, (size_t)(second - first - 1));
	if (!fy_is_mapping(header) || !fy_is_mapping(claims) ||
	    fy_not_equal(fy_get(header, "alg", ""), "RS256") ||
	    fy_is_valid(fy_get(header, "crit", fy_invalid)) ||
	    fy_str_empty(fy_get(header, "kid", "")))
		return fy_invalid;
	keys = fy_get(jwks, "keys", fy_invalid);
	if (!fy_is_sequence(keys))
		return fy_invalid;
	fy_foreach(jwk, keys) {
		if (fy_not_equal(fy_get(jwk, "kid", ""), fy_get(header, "kid", "")) ||
		    fy_not_equal(fy_get(jwk, "kty", ""), "RSA") ||
		    fy_not_equal(fy_get(jwk, "use", "sig"), "sig") ||
		    fy_not_equal(fy_get(jwk, "alg", "RS256"), "RS256"))
			continue;
		key = auth_jwk_key(jwk);
		break;
	}
	if (!key)
		return fy_invalid;
	signature = fyai_base64url_decode(second + 1, &len);
	md = EVP_MD_CTX_new();
	if (!signature || !md)
		goto invalid;
	rc = EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, key);
	if (rc != 1)
		goto invalid;
	rc = EVP_DigestVerify(md, signature, len, (const unsigned char *)token,
			      (size_t)(second - token));
	if (rc != 1)
		goto invalid;
	aud = fy_get(claims, "aud", fy_invalid);
	if (fy_is_string(aud))
		audience = fy_equal(aud, client_id);
	else if (fy_is_sequence(aud)) {
		fy_foreach(item, aud) {
			if (fy_equal(item, client_id))
				audience = true;
		}
	}
	/* With more than one audience, "azp" must say which one asked. */
	if (!audience ||
	    (fy_is_sequence(aud) && fy_len(aud) > 1 &&
	     fy_is_invalid(fy_get(claims, "azp", fy_invalid))) ||
	    fy_not_equal(fy_get(claims, "iss", ""), issuer) ||
	    fy_str_empty(fy_get(claims, "sub", "")) ||
	    fy_get(claims, "exp", 0LL) <= (long long)now ||
	    fy_get(claims, "iat", 0LL) <= 0 ||
	    fy_get(claims, "iat", 0LL) > (long long)now + 5 ||
	    fy_get(claims, "nbf", 0LL) > (long long)now + 5 ||
	    (nonce && fy_not_equal(fy_get(claims, "nonce", ""), nonce)) ||
	    (!fy_str_empty(subject) && fy_not_equal(fy_get(claims, "sub", ""), subject)) ||
	    (fy_is_valid(fy_get(claims, "azp", fy_invalid)) &&
	     fy_not_equal(fy_get(claims, "azp", ""), client_id)))
		goto invalid;
	goto out;
invalid:
	claims = fy_invalid;
out:
	EVP_MD_CTX_free(md);
	EVP_PKEY_free(key);
	free(signature);
	return claims;
}
