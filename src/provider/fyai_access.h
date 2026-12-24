/*
 * fyai_access.h - trusted provider access policies
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_ACCESS_H
#define FYAI_ACCESS_H

#include <stdbool.h>

enum fyai_access_policy {
	FYAI_ACCESS_STANDARD,
	FYAI_ACCESS_OPENCODE_GO,
};

const char *fyai_access_policy_name(enum fyai_access_policy policy);

/* Parse a catalogue policy name. Unknown names are rejected. */
bool fyai_access_policy_parse(const char *name,
			      enum fyai_access_policy *policy);

/* The conversation header that a policy requires, or NULL. */
const char *fyai_access_session_header(enum fyai_access_policy policy);

/* True for an opaque conversation ID in the accepted wire form. */
bool fyai_access_session_id_valid(const char *id);

#endif
