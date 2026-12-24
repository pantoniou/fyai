/*
 * fyai_provider_error.h - provider error decoding and classification
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_PROVIDER_ERROR_H
#define FYAI_PROVIDER_ERROR_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai.h"

/*
 * What a provider failure means to the caller. The wire names differ between
 * providers and endpoints; the catalogue access policy selects the wording
 * of the diagnostic, never the classification.
 */
enum fyai_provider_error_kind {
	FYAI_PERR_NONE,
	FYAI_PERR_AUTH,		/* credential rejected */
	FYAI_PERR_ENTITLEMENT,	/* credential valid, subscription not covered */
	FYAI_PERR_SESSION,	/* request identity missing or rejected */
	FYAI_PERR_QUOTA,	/* included allowance exhausted */
	FYAI_PERR_CONTEXT,	/* request exceeds the model context window */
	FYAI_PERR_TRANSIENT,	/* throttle or temporary unavailability */
	FYAI_PERR_REQUEST,	/* rejected request or unsupported parameter */
	FYAI_PERR_OTHER,
};

struct fyai_provider_error {
	enum fyai_provider_error_kind kind;
	long status;		/* HTTP status, or 0 for an error inside a stream */
	const char *type;	/* provider error type, or NULL */
	const char *code;	/* provider error code, or NULL */
	const char *message;	/* provider message, or NULL */
	const char *resets_at;	/* provider reset time, or NULL */
	bool retryable;		/* repeating the request may succeed */
};

/*
 * Decode an error object (an OpenAI, Anthropic, or OpenCode error mapping) and
 * classify it. Returns true when @doc is a mapping; @out is always filled.
 */
bool fyai_provider_error_decode(struct fy_generic_builder *gb,
				fy_generic doc, long status,
				struct fyai_provider_error *out);

/*
 * Parse an HTTP response body and decode it. Returns true when @body is a
 * JSON mapping; @out is always filled and carries @status when the body is
 * not usable.
 */
bool fyai_provider_error_parse(struct fy_generic_builder *gb, long status,
			       const char *body, size_t len,
			       struct fyai_provider_error *out);

/* Describe @err into @buf for a diagnostic, naming the policy where it applies. */
void fyai_provider_error_describe(const struct fyai_provider_error *err,
				  enum fyai_access_policy policy,
				  char *buf, size_t size);

#endif
