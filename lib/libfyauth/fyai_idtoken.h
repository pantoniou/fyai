/*
 * fyai_idtoken.h - verification of an OpenID Connect ID token
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_IDTOKEN_H
#define FYAI_IDTOKEN_H

#include <time.h>

#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

/*
 * The claims of @token, an RS256 ID token of @issuer for @client_id that a key
 * of @jwks signed and that is valid at @now. @nonce and @subject are checked
 * when given. The claims live in @gb; an invalid token returns fy_invalid.
 */
fy_generic fyai_auth_verify_id_token(struct fy_generic_builder *gb,
		const char *token, fy_generic jwks, const char *issuer,
		const char *client_id, const char *nonce, const char *subject,
		time_t now)
	FY_EXPORT;

#endif
