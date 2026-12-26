/* SPDX-License-Identifier: MIT */
/* Base64 decoding. */
#include <stdlib.h>
#include <string.h>

#include "fyai_base64.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(auth, malformed_base64, auth_malformed_base64)
FYAI_TEST_ENTRY(auth, base64_decode, auth_base64_decode)

int auth_malformed_base64(void)
{
	const char *cases[] = { "A", "!!!!", "AB=C", "A.AA", "AA+_", NULL };
	unsigned char *decoded;
	size_t len, i;

	for (i = 0; cases[i]; i++) {
		decoded = fyai_base64url_decode(cases[i], &len);
		FYAI_TCHECK(!decoded);
	}
	decoded = fyai_base64url_decode("SGVsbG8", &len);
	FYAI_TCHECK(decoded && len == 5 && !memcmp(decoded, "Hello", 5));
	free(decoded);
	return 0;
}

int auth_base64_decode(void)
{
	unsigned char *decoded;
	size_t len;

	decoded = fyai_base64_decode("SGVsbG8=", &len);
	FYAI_TCHECK(decoded && len == 5 && !memcmp(decoded, "Hello", 5));
	free(decoded);
	decoded = fyai_base64_decode("SGVs\nbG8", &len);
	FYAI_TCHECK(decoded && len == 5 && !memcmp(decoded, "Hello", 5));
	free(decoded);
	decoded = fyai_base64_decode("-_8", &len);
	FYAI_TCHECK(decoded && len == 2 && decoded[0] == 0xfb &&
		    decoded[1] == 0xff);
	free(decoded);
	FYAI_TCHECK(!fyai_base64_decode("", &len));
	FYAI_TCHECK(!fyai_base64_decode("A!B", &len));
	return 0;
}
