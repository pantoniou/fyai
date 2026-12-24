/*
 * fyai_access.c - trusted provider access policies
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "fyai_access.h"

const char *fyai_access_policy_name(enum fyai_access_policy policy)
{
	switch (policy) {
	case FYAI_ACCESS_STANDARD:
		return "standard";
	case FYAI_ACCESS_OPENCODE_GO:
		return "opencode-go";
	}
	return NULL;
}

bool fyai_access_policy_parse(const char *name,
			      enum fyai_access_policy *policy)
{
	enum fyai_access_policy value;

	if (!name)
		return false;
	if (!strcmp(name, "standard"))
		value = FYAI_ACCESS_STANDARD;
	else if (!strcmp(name, "opencode-go"))
		value = FYAI_ACCESS_OPENCODE_GO;
	else
		return false;
	if (policy)
		*policy = value;
	return true;
}

const char *fyai_access_session_header(enum fyai_access_policy policy)
{
	if (policy == FYAI_ACCESS_OPENCODE_GO)
		return "x-opencode-session";
	return NULL;
}

bool fyai_access_session_id_valid(const char *id)
{
	const char *p;

	if (!id || strlen(id) != 32)
		return false;
	for (p = id; *p; p++)
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f')))
			return false;
	return true;
}
