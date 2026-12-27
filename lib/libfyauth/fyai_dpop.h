/*
 * fyai_dpop.h - DPoP proofs (RFC 9449)
 *
 * A token that an authorization server binds to a key is of use only with a
 * proof signed by that key, one for each request. The server can ask for a
 * nonce in the proof; the owner keeps the last one of each server.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_DPOP_H
#define FYAI_DPOP_H

#include <stddef.h>

#include <openssl/evp.h>
#include <libfyaml/libfyaml-util.h>

/*
 * The proof for a request of @method on @url, allocated, or NULL. The query
 * and the fragment of @url are not part of it. @token is the access token
 * that goes with the request, and @nonce what the server asked for; each can
 * be NULL or empty.
 */
char *fyai_dpop_proof(EVP_PKEY *key, const char *method, const char *url,
		      const char *token, const char *nonce)
	FY_EXPORT;

/* Keep in @noncep the nonce that the header line @line gives, if it gives one. */
void fyai_dpop_nonce_header(char **noncep, const char *line, size_t len)
	FY_EXPORT;

#endif
