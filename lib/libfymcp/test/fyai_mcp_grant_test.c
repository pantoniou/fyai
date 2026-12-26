/* SPDX-License-Identifier: MIT */
/* The form bodies of a token request. */
#include <stdlib.h>
#include <string.h>

#include "fyai_buf.h"
#include "fyai_jose.h"
#include "fyai_mcp_grant.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

#include "../../libfyauth/test/fyai_jws_test.h"

FYAI_TEST_ENTRY(jose, form_and_assertion, jose_form_test)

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
