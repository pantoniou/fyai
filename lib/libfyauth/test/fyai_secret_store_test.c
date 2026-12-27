/* SPDX-License-Identifier: MIT */
/*
 * The secret stores. The tests use account names of their own, which hold the
 * PID, and remove them before they check anything.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fyai_secret_store.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(secret_store, none_holds_nothing, secret_none_test)
FYAI_TEST_ENTRY(secret_store, platform_choice, secret_choice_test)
FYAI_TEST_ENTRY(secret_store, keyctl_roundtrip, secret_keyctl_test)

int secret_none_test(void)
{
	const struct fyai_secret_store *s = &fyai_secret_store_none;
	char *value = (char *)"stale";
	size_t len = 9;
	int rc;

	FYAI_TCHECK(!strcmp(s->name, "unavailable"));
	rc = s->get("fyai-test", "account", &value, &len);
	FYAI_TCHECK(rc == FYAI_SECRET_UNSUPPORTED && !value && !len);
	rc = s->set("fyai-test", NULL, "account", "x", 1);
	FYAI_TCHECK(rc == FYAI_SECRET_UNSUPPORTED);
	rc = s->del("fyai-test", "account");
	FYAI_TCHECK(rc == FYAI_SECRET_UNSUPPORTED);
	return 0;
}

/* The stores of the login are not touched: only their choice is checked. */
int secret_choice_test(void)
{
	const struct fyai_secret_store *sys = fyai_secret_store_system();
	const struct fyai_secret_store *ring = fyai_secret_store_keyring();

	FYAI_TCHECK(sys && ring);
#if defined(__linux__)
	FYAI_TCHECK(sys == &fyai_secret_store_keyctl);
#elif defined(__APPLE__)
	FYAI_TCHECK(sys == &fyai_secret_store_keychain);
	FYAI_TCHECK(ring == &fyai_secret_store_keychain);
#else
	FYAI_TCHECK(sys == &fyai_secret_store_none);
#endif
	FYAI_TCHECK(ring->name && ring->get && ring->set && ring->del);
	FYAI_TCHECK(ring != &fyai_secret_store_keyctl);
	return 0;
}

int secret_keyctl_test(void)
{
	const struct fyai_secret_store *s = &fyai_secret_store_keyctl;
	static const char first[] = "first\0value";
	static const char second[] = "a longer second value";
	char account[96], *v1 = NULL, *v2 = NULL, *v3 = NULL;
	size_t l1 = 0, l2 = 0, l3 = 1;
	int absent, set1, get1 = -1, set2 = -1, get2 = -1, del1, del2, gone;

	fyai_test_path(account, sizeof(account), "fyai-test-keyctl-%ld-%ld",
		       (long)getpid(), (long)time(NULL));

	absent = s->get("fyai-test", account, &v3, &l3);
	if (absent == FYAI_SECRET_UNSUPPORTED)
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(absent == FYAI_SECRET_NOT_FOUND && !v3 && !l3);

	set1 = s->set("fyai-test", "fyai test key", account, first,
		      sizeof(first) - 1);
	if (set1 == FYAI_SECRET_UNSUPPORTED)
		return FYAI_TEST_SKIP;
	if (!set1) {
		get1 = s->get("fyai-test", account, &v1, &l1);
		set2 = s->set("fyai-test", NULL, account, second,
			      strlen(second));
		get2 = s->get("fyai-test", account, &v2, &l2);
	}
	/* Remove the key before any check can end the test. */
	del1 = s->del("fyai-test", account);
	del2 = s->del("fyai-test", account);
	gone = s->get("fyai-test", account, &v3, &l3);

	FYAI_TCHECK(set1 == FYAI_SECRET_OK);
	FYAI_TCHECK(get1 == FYAI_SECRET_OK && l1 == sizeof(first) - 1);
	FYAI_TCHECK(!memcmp(v1, first, sizeof(first)));
	FYAI_TCHECK(set2 == FYAI_SECRET_OK);
	FYAI_TCHECK(get2 == FYAI_SECRET_OK && l2 == strlen(second));
	FYAI_TCHECK(!strcmp(v2, second));
	FYAI_TCHECK(del1 == FYAI_SECRET_OK);
	FYAI_TCHECK(del2 == FYAI_SECRET_NOT_FOUND);
	FYAI_TCHECK(gone == FYAI_SECRET_NOT_FOUND && !v3);
	free(v1);
	free(v2);
	return 0;
}
