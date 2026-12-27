/*
 * fyai_jose.h - keys and signed JSON Web Tokens of an OAuth client
 *
 * The client signs two things: the assertion of private_key_jwt (RFC 7523)
 * and a DPoP proof (RFC 9449). A P-256 key signs ES256 and an RSA key signs
 * RS256.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_JOSE_H
#define FYAI_JOSE_H

#include <stddef.h>

#include <openssl/evp.h>
#include <libfyaml/libfyaml-util.h>

/* A new P-256 key, or NULL. */
EVP_PKEY *fyai_jose_key_new(void)
	FY_EXPORT;
/* The private key of the PEM text @pem, or NULL. */
EVP_PKEY *fyai_jose_key_load(const char *pem)
	FY_EXPORT;
/* The PEM text of @key, allocated; the caller clears and frees it. */
char *fyai_jose_key_pem(EVP_PKEY *key)
	FY_EXPORT;
/* "ES256" or "RS256", or NULL for a key that signs neither. */
const char *fyai_jose_alg(EVP_PKEY *key)
	FY_EXPORT;
/* The public JWK of a P-256 @key as JSON, allocated, or NULL. */
char *fyai_jose_jwk(EVP_PKEY *key)
	FY_EXPORT;
/*
 * The compact JWS of @claims under @header, both JSON. @header names the alg
 * of fyai_jose_alg(). Allocated, or NULL.
 */
char *fyai_jose_sign(EVP_PKEY *key, const char *header, const char *claims)
	FY_EXPORT;
/* 128 random bits as base64url, for a jti; allocated, or NULL. */
char *fyai_jose_id(void)
	FY_EXPORT;

#endif
