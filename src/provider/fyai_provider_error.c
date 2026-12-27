/*
 * fyai_provider_error.c - provider error decoding and classification
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fyai_access.h"
#include "fyai_provider_error.h"
#include "utils.h"

/*
 * The names that have been observed from the supported endpoints or defined
 * by the documented subscription error shapes. A name can be either the
 * mapping's `type` or its `code`; providers use both positions.
 */
static const char *const perr_auth_names[] = {
	"authentication_error",
	"invalid_api_key",
	"AuthError",
};

static const char *const perr_entitlement_names[] = {
	"EntitlementError",
};

static const char *const perr_session_names[] = {
	"MissingSessionID",
	"InvalidSessionID",
};

static const char *const perr_quota_names[] = {
	"insufficient_quota",
	"quota_exceeded",
	"usage_limit_exceeded",
	"billing_hard_limit_reached",
	"subscription_sharing_usage_limit_exceeded",
	"chatpass_v2_scope_not_authorized",
	"chatpass_v2_invalid_authorization_context",
};

static const char *const perr_transient_names[] = {
	"rate_limit_error",
	"rate_limit_exceeded",
	"server_error",
	"service_unavailable",
	"overloaded_error",
	"api_error",
	"temporarily_unavailable",
	"too_many_requests",
	"subscription_sharing_usage_unavailable",
	"subscription_sharing_user_unavailable",
};

static const char *const perr_context_names[] = {
	"context_length_exceeded",
	"context_window_exceeded",
	"max_tokens_exceeded",
};

/* Error messages that report an overflow without a structured code. */
static const char *const perr_context_messages[] = {
	"context length",
	"context window",
	"maximum context",
	"prompt is too long",
	"input is too long",
	"too many tokens",
};

static bool perr_has_name(const struct fyai_provider_error *err,
			  const char *const *names, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++) {
		if (err->type && !strcmp(err->type, names[i]))
			return true;
		if (err->code && !strcmp(err->code, names[i]))
			return true;
	}
	return false;
}

static bool perr_message_has(const char *message,
			     const char *const *needles, size_t count)
{
	size_t i;

	if (!message)
		return false;
	for (i = 0; i < count; i++)
		if (strcasestr(message, needles[i]))
			return true;
	return false;
}

/*
 * A message can report an overflow only for a request that the provider
 * found too large, or inside a stream. A 429 such as "too many tokens, wait"
 * is a rate limit and must stay retryable.
 */
static bool perr_message_is_context(const struct fyai_provider_error *err)
{
	if (err->status >= 300 && err->status != 400 && err->status != 413 &&
	    err->status != 422)
		return false;
	if (perr_has_name(err, perr_transient_names,
			  ARRAY_SIZE(perr_transient_names)))
		return false;
	return perr_message_has(err->message, perr_context_messages,
				ARRAY_SIZE(perr_context_messages));
}

static void perr_classify(struct fyai_provider_error *err)
{
	if (err->status == 401 ||
	    perr_has_name(err, perr_auth_names, ARRAY_SIZE(perr_auth_names))) {
		err->kind = FYAI_PERR_AUTH;
		err->retryable = false;
		return;
	}
	if (err->status == 403 ||
	    perr_has_name(err, perr_entitlement_names,
			  ARRAY_SIZE(perr_entitlement_names))) {
		err->kind = FYAI_PERR_ENTITLEMENT;
		err->retryable = false;
		return;
	}
	if (perr_has_name(err, perr_session_names,
			  ARRAY_SIZE(perr_session_names))) {
		err->kind = FYAI_PERR_SESSION;
		err->retryable = false;
		return;
	}
	if (perr_has_name(err, perr_quota_names, ARRAY_SIZE(perr_quota_names))) {
		err->kind = FYAI_PERR_QUOTA;
		err->retryable = false;
		return;
	}
	if (perr_has_name(err, perr_context_names,
			  ARRAY_SIZE(perr_context_names)) ||
	    perr_message_is_context(err)) {
		err->kind = FYAI_PERR_CONTEXT;
		err->retryable = false;
		return;
	}

	/*
	 * An HTTP failure follows the retry set of fyai_http_transient(): a
	 * 529 overloaded reply is reported, not repeated. Status 0 and 2xx
	 * carry an error object inside a stream, where the provider's own
	 * type and code decide.
	 */
	if (err->status >= 400) {
		if (err->status == 408 || err->status == 429 ||
		    err->status == 500 || err->status == 502 ||
		    err->status == 503 || err->status == 504) {
			err->kind = FYAI_PERR_TRANSIENT;
			err->retryable = true;
			return;
		}
		if (err->status >= 500) {
			err->kind = FYAI_PERR_TRANSIENT;
			err->retryable = false;
			return;
		}
		err->kind = FYAI_PERR_REQUEST;
		err->retryable = false;
		return;
	}
	if (perr_has_name(err, perr_transient_names,
			  ARRAY_SIZE(perr_transient_names)) ||
	    err->status == 408 || err->status == 429) {
		err->kind = FYAI_PERR_TRANSIENT;
		err->retryable = true;
		return;
	}
	err->kind = FYAI_PERR_OTHER;
	err->retryable = false;
}

static const char *perr_string(struct fy_generic_builder *gb, fy_generic doc,
			       const char *key)
{
	fy_generic value;
	const char *text;

	value = fy_get(doc, key, fy_invalid);
	if (!fy_is_string(value))
		return NULL;
	text = fy_castp(&value, "");
	if (!text || !*text)
		return NULL;
	/* An inplace string lives in @value, so keep a stable copy. */
	return gb ? fy_gb_intern_string(gb, text) : NULL;
}

bool fyai_provider_error_decode(struct fy_generic_builder *gb, fy_generic doc,
				long status,
				struct fyai_provider_error *out)
{
	fy_generic err;

	if (!gb || !out)
		return false;
	memset(out, 0, sizeof(*out));
	out->status = status;
	if (!fy_is_valid(doc) || !fy_is_mapping(doc)) {
		perr_classify(out);
		return false;
	}

	err = fy_get(doc, "error", fy_invalid);
	if (fy_is_mapping(err)) {
		doc = err;
	} else if (fy_is_string(err)) {
		out->message = perr_string(gb, doc, "error");
	}

	out->type = perr_string(gb, doc, "type");
	out->code = perr_string(gb, doc, "code");
	if (!out->message)
		out->message = perr_string(gb, doc, "message");
	if (!out->message)
		out->message = perr_string(gb, doc, "detail");
	out->resets_at = perr_string(gb, doc, "resetsAt");
	if (!out->resets_at)
		out->resets_at = perr_string(gb, doc, "resets_at");
	if (!out->resets_at)
		out->resets_at = perr_string(gb, doc, "reset_at");

	perr_classify(out);
	return true;
}

bool fyai_provider_error_parse(struct fy_generic_builder *gb, long status,
			       const char *body, size_t len,
			       struct fyai_provider_error *out)
{
	fy_generic doc;

	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	out->status = status;
	if (!gb || !body || !len) {
		perr_classify(out);
		return false;
	}
	doc = fyut_parse_json_string_size(gb, body, len);
	if (!fy_is_valid(doc) || !fy_is_mapping(doc)) {
		perr_classify(out);
		return false;
	}
	return fyai_provider_error_decode(gb, doc, status, out);
}

static void perr_append(char *buf, size_t size, const char *text)
{
	size_t len;

	len = strlen(buf);
	if (len >= size)
		return;
	snprintf(buf + len, size - len, "%s", text);
}

void fyai_provider_error_describe(const struct fyai_provider_error *err,
				  enum fyai_access_policy policy,
				  char *buf, size_t size)
{
	const char *detail;
	const char *header;
	bool go;

	if (!buf || !size)
		return;
	buf[0] = '\0';
	if (!err) {
		snprintf(buf, size, "provider request failed");
		return;
	}

	go = policy == FYAI_ACCESS_OPENCODE_GO;
	header = fyai_access_session_header(policy);
	detail = err->message && *err->message ? err->message :
		 err->code && *err->code ? err->code :
		 err->type && *err->type ? err->type : NULL;

	switch (err->kind) {
	case FYAI_PERR_AUTH:
		snprintf(buf, size, "%s rejected the API key",
			 go ? "OpenCode Go" : "provider");
		break;
	case FYAI_PERR_ENTITLEMENT:
		if (go)
			snprintf(buf, size, "OpenCode Go is not enabled for this API key");
		else
			snprintf(buf, size, "provider refused the credential");
		break;
	case FYAI_PERR_SESSION:
		if (go && header)
			snprintf(buf, size, "OpenCode Go rejected the request identity (%s)",
				 header);
		else if (go)
			snprintf(buf, size, "OpenCode Go rejected the request identity");
		else
			snprintf(buf, size, "provider rejected the request identity");
		break;
	case FYAI_PERR_QUOTA:
		snprintf(buf, size, "%s included usage limit reached",
			 go ? "OpenCode Go" : "provider");
		break;
	case FYAI_PERR_CONTEXT:
		snprintf(buf, size, "%s request exceeds the model context window",
			 go ? "OpenCode Go" : "provider");
		break;
	case FYAI_PERR_TRANSIENT:
		snprintf(buf, size, "%s is temporarily unavailable",
			 go ? "OpenCode Go" : "provider");
		break;
	case FYAI_PERR_REQUEST:
		snprintf(buf, size, "%s rejected the request",
			 go ? "OpenCode Go" : "provider");
		break;
	case FYAI_PERR_NONE:
	case FYAI_PERR_OTHER:
	default:
		snprintf(buf, size, "%s request failed",
			 go ? "OpenCode Go" : "provider");
		break;
	}

	if (err->status > 0) {
		perr_append(buf, size, " (HTTP ");
		snprintf(buf + strlen(buf), size - strlen(buf), "%ld", err->status);
		perr_append(buf, size, ")");
	}
	if (detail) {
		perr_append(buf, size, ": ");
		perr_append(buf, size, detail);
	}
	if (err->resets_at) {
		perr_append(buf, size, "; resets at ");
		perr_append(buf, size, err->resets_at);
	}
	if (err->kind == FYAI_PERR_CONTEXT)
		perr_append(buf, size, "; compact or clear the conversation");
	else if (err->kind == FYAI_PERR_QUOTA && go)
		perr_append(buf, size,
			    "; wait for the limit to reset or switch to a free model");
}
