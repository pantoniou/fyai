/*
 * fyai_provider_error_test.c - provider error classification tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The shapes below come from the documented OpenCode Go errors and from
 * unauthenticated requests to its inference and usage endpoints. Decision and
 * other grammars use the same envelopes with their own wire type names.
 */

/* Diagnostics raised from this file are the test harness's own. */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_provider_error.h"
#include "utils.h"

#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(provider_error, decode_shapes, provider_error_decode_shapes)
FYAI_TEST_ENTRY(provider_error, classification, provider_error_classification)
FYAI_TEST_ENTRY(provider_error, descriptions, provider_error_descriptions)

static struct fy_generic_builder *perr_builder(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };

	return fy_generic_builder_create(&cfg);
}

static bool perr_parse(struct fy_generic_builder *gb, long status,
		       const char *body,
		       struct fyai_provider_error *err)
{
	return fyai_provider_error_parse(gb, status, body, strlen(body), err);
}

int provider_error_decode_shapes(void)
{
	struct fyai_provider_error err;
	struct fy_generic_builder *gb;

	gb = perr_builder();
	FYAI_TCHECK(gb);

	/* The Chat Completions 401 shape. */
	FYAI_TCHECK(perr_parse(gb, 401,
		"{\"error\":{\"type\":\"authentication_error\",\"message\":\"Invalid credential\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_AUTH);
	FYAI_TCHECK(err.status == 401);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(!strcmp(err.type, "authentication_error"));
	FYAI_TCHECK(!strcmp(err.message, "Invalid credential"));

	/* The Messages endpoint adds the top-level error envelope. */
	FYAI_TCHECK(perr_parse(gb, 401,
		"{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"Invalid credential\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_AUTH);
	FYAI_TCHECK(!strcmp(err.message, "Invalid credential"));

	/* A key that Go does not cover returns the documented 403 shape. */
	FYAI_TCHECK(perr_parse(gb, 403,
		"{\"type\":\"error\",\"error\":{\"type\":\"EntitlementError\",\"message\":\"OpenCode Go subscription required.\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_ENTITLEMENT);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(!strcmp(err.type, "EntitlementError"));
	FYAI_TCHECK(!strcmp(err.message, "OpenCode Go subscription required."));

	/* A request without the session header is refused before routing. */
	FYAI_TCHECK(perr_parse(gb, 400,
		"{\"type\":\"error\",\"error\":{\"type\":\"MissingSessionID\",\"message\":\"Request is missing x-opencode-session and cannot be routed efficiently.\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_SESSION);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(!strcmp(err.type, "MissingSessionID"));

	/* The streamed rate limit uses code, not only type. */
	FYAI_TCHECK(perr_parse(gb, 200,
		"{\"error\":{\"message\":\"Rate limit reached for model\",\"type\":\"tokens\",\"code\":\"rate_limit_exceeded\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(err.status == 200);
	FYAI_TCHECK(!strcmp(err.code, "rate_limit_exceeded"));
	FYAI_TCHECK(!strcmp(err.message, "Rate limit reached for model"));

	/* A spent quota arrives with 429 too, but is not retryable. */
	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"error\":{\"message\":\"You exceeded your current quota\",\"type\":\"insufficient_quota\",\"code\":\"insufficient_quota\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_QUOTA);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(!strcmp(err.message, "You exceeded your current quota"));

	/* A context overflow can carry only a request type and a code. */
	FYAI_TCHECK(perr_parse(gb, 400,
		"{\"error\":{\"type\":\"invalid_request_error\",\"code\":\"context_length_exceeded\",\"message\":\"prompt is too long\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_CONTEXT);
	FYAI_TCHECK(!err.retryable);

	/* An error may carry a reset time for its quota window. */
	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"error\":{\"type\":\"insufficient_quota\",\"message\":\"limit reached\",\"resetsAt\":\"2026-11-21T15:00:00.000Z\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_QUOTA);
	FYAI_TCHECK(!strcmp(err.resets_at, "2026-11-21T15:00:00.000Z"));

	/* A body that is not JSON still classifies from the status. */
	FYAI_TCHECK(!perr_parse(gb, 503, "<html>bad gateway</html>",
				 &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(err.status == 503);
	FYAI_TCHECK(!err.message);

	/* An empty 429 is a transient throttle, not an exhausted allowance. */
	FYAI_TCHECK(!fyai_provider_error_parse(gb, 429, "", 0,
					       &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);

	fy_generic_builder_destroy(gb);
	return 0;
}

int provider_error_classification(void)
{
	struct fyai_provider_error err;
	static const char *const quota_message =
		"{\"error\":{\"message\":\"This model's maximum context length is 8192 tokens\",\"type\":\"invalid_request_error\"}}";
	struct fy_generic_builder *gb;

	gb = perr_builder();
	FYAI_TCHECK(gb);

	/* The policy names diagnostics; it never changes the decision. */
	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"error\":{\"type\":\"rate_limit_error\",\"message\":\"slow down\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"error\":{\"type\":\"rate_limit_error\",\"message\":\"slow down\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);

	/* Status 401 and 403 are decisive. */
	FYAI_TCHECK(perr_parse(gb, 401, "{}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_AUTH);
	FYAI_TCHECK(perr_parse(gb, 403, "{}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_ENTITLEMENT);

	/* 408 and 5xx remain transient; an ordinary 4xx is not. */
	FYAI_TCHECK(perr_parse(gb, 408, "{}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(perr_parse(gb, 500, "{}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	/* 529 is reported as an unavailable provider, but not repeated. */
	FYAI_TCHECK(perr_parse(gb, 529,
		"{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"mock overloaded\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(perr_parse(gb, 400,
		"{\"error\":{\"type\":\"invalid_request_error\",\"message\":\"bad parameter\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_REQUEST);
	FYAI_TCHECK(!err.retryable);
	FYAI_TCHECK(perr_parse(gb, 404, "{}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_REQUEST);

	/* A message-only overflow is still a context failure. */
	FYAI_TCHECK(perr_parse(gb, 400, quota_message, &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_CONTEXT);
	FYAI_TCHECK(!err.retryable);

	/* A rate limit that counts tokens is not an overflow. */
	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"message\":\"Too many tokens, please wait before trying again.\"}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(perr_parse(gb, 0,
		"{\"error\":{\"type\":\"rate_limit_error\",\"message\":\"too many tokens\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(perr_parse(gb, 413,
		"{\"message\":\"prompt is too long\"}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_CONTEXT);

	/* A stream error with no status keeps the old transient rules. */
	FYAI_TCHECK(perr_parse(gb, 0,
		"{\"error\":{\"type\":\"overloaded_error\",\"message\":\"busy\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_TRANSIENT);
	FYAI_TCHECK(err.retryable);
	FYAI_TCHECK(perr_parse(gb, 0,
		"{\"error\":{\"type\":\"invalid_request_error\",\"message\":\"bad\"}}", &err));
	FYAI_TCHECK(err.kind == FYAI_PERR_OTHER);
	FYAI_TCHECK(!err.retryable);

	fy_generic_builder_destroy(gb);
	return 0;
}

int provider_error_descriptions(void)
{
	struct fyai_provider_error err;
	struct fy_generic_builder *gb;
	char text[512];

	gb = perr_builder();
	FYAI_TCHECK(gb);

	/* The Go policy names the subscription and the required header. */
	FYAI_TCHECK(perr_parse(gb, 401,
		"{\"error\":{\"type\":\"authentication_error\",\"message\":\"Invalid credential\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "OpenCode Go rejected the API key"));
	FYAI_TCHECK(strstr(text, "(HTTP 401)"));
	FYAI_TCHECK(strstr(text, "Invalid credential"));

	FYAI_TCHECK(perr_parse(gb, 403,
		"{\"type\":\"error\",\"error\":{\"type\":\"EntitlementError\",\"message\":\"OpenCode Go subscription required.\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "OpenCode Go is not enabled for this API key"));
	FYAI_TCHECK(strstr(text, "(HTTP 403)"));
	FYAI_TCHECK(strstr(text, "OpenCode Go subscription required."));

	FYAI_TCHECK(perr_parse(gb, 400,
		"{\"type\":\"error\",\"error\":{\"type\":\"MissingSessionID\",\"message\":\"Request is missing x-opencode-session.\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "rejected the request identity"));
	FYAI_TCHECK(strstr(text, "x-opencode-session"));
	FYAI_TCHECK(strstr(text, "(HTTP 400)"));

	FYAI_TCHECK(perr_parse(gb, 429,
		"{\"error\":{\"type\":\"insufficient_quota\",\"message\":\"limit reached\",\"resetsAt\":\"2026-11-21T15:00:00.000Z\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "included usage limit reached"));
	FYAI_TCHECK(strstr(text, "resets at 2026-11-21T15:00:00.000Z"));
	FYAI_TCHECK(strstr(text, "wait for the limit to reset"));

	FYAI_TCHECK(perr_parse(gb, 400,
		"{\"error\":{\"code\":\"context_length_exceeded\",\"message\":\"prompt is too long\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "context window"));
	FYAI_TCHECK(strstr(text, "compact or clear the conversation"));

	/* The generic policy keeps the HTTP reason and the provider message. */
	FYAI_TCHECK(perr_parse(gb, 500,
		"{\"error\":{\"type\":\"server_error\",\"message\":\"mock boom\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_STANDARD,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "provider is temporarily unavailable"));
	FYAI_TCHECK(strstr(text, "(HTTP 500)"));
	FYAI_TCHECK(strstr(text, "mock boom"));

	/* A stream error has no HTTP status to print. */
	FYAI_TCHECK(perr_parse(gb, 0,
		"{\"error\":{\"code\":\"rate_limit_exceeded\",\"message\":\"Rate limit reached\"}}", &err));
	fyai_provider_error_describe(&err, FYAI_ACCESS_OPENCODE_GO,
				     text, sizeof(text));
	FYAI_TCHECK(strstr(text, "OpenCode Go is temporarily unavailable"));
	FYAI_TCHECK(strstr(text, "Rate limit reached"));
	FYAI_TCHECK(!strstr(text, "(HTTP 0)"));

	fy_generic_builder_destroy(gb);
	return 0;
}
