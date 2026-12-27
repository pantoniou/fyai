/*
 * fyai_sub_go.c - the OpenCode Go subscription
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * A provider whose catalogue entry has a usage_url reports one meter per
 * window there. The request uses the API key of the provider, directly or
 * through the usage profile of the credential transport.
 */

#define FYAI_MODULE FYAIEM_AUTH

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <curl/curl.h>

#include "fyai.h"
#include "fyai_config.h"
#include "fyai_cred.h"
#include "fyai_curl.h"
#include "fyai_link.h"
#include "fyai_provider_error.h"
#include "fyai_secret.h"
#include "fyai_sub.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_cfg.h"
#include "fyai_transport_client.h"
#include "utils.h"

#define USAGE_TIMEOUT_S		60L

struct sub_go {
	struct curl_slist *headers;
	CURL *curl;
	struct fyai_curl_transfer *xfer;
	struct fyai_tcall *call;
	long status;
	CURLcode code;
	enum fyai_tcall_end end;
	char message[256];
	bool transport;
};

static long long usage_window_duration_s(const char *window)
{
	if (!strcmp(window, "rolling"))
		return 5 * 60 * 60;
	if (!strcmp(window, "weekly"))
		return 7 * 24 * 60 * 60;
	return 0;
}

bool fyai_usage_go_parse(struct fy_generic_builder *gb, const char *provider,
			 const char *body, size_t len, long long observed_at,
			 fy_generic *out)
{
	fy_generic doc, usage, key, value, status, percent, resets;
	fy_generic rows, row;
	const char *provider_name;
	const char *name;
	long long duration;

	if (out)
		*out = fy_invalid;
	if (!gb || !out || !body || !len)
		return false;
	doc = fyut_parse_json_string_size(gb, body, len);
	if (!fy_is_valid(doc) || !fy_is_mapping(doc))
		return false;
	usage = fy_get(doc, "usage", fy_invalid);
	if (!fy_is_mapping(usage))
		return false;
	if (!provider || !*provider)
		provider = "opencode-go";
	provider_name = fy_gb_intern_string(gb, provider);
	if (!provider_name)
		return false;

	rows = fy_seq_empty;
	fy_foreach_key_value(key, value, usage) {
		if (!fy_is_string(key) || !fy_is_mapping(value))
			return false;
		name = fy_gb_intern_string(gb, fy_castp(&key, ""));
		if (!name)
			return false;
		row = fy_mapping(gb,
			"provider", provider_name,
			"window", name,
			"observed_at", observed_at);
		duration = usage_window_duration_s(name);
		if (duration > 0)
			row = fy_assoc(gb, row, "duration_s", duration);
		status = fy_get(value, "status", fy_invalid);
		if (fy_is_string(status))
			row = fy_assoc(gb, row, "status",
				       fy_gb_intern_string(gb,
							fy_castp(&status, "")));
		percent = fy_get(value, "percent", fy_invalid);
		if (fy_is_int(percent) || fy_is_float(percent))
			row = fy_assoc(gb, row, "percent", percent);
		resets = fy_get(value, "resetsAt", fy_invalid);
		if (!fy_is_string(resets))
			resets = fy_get(value, "resets_at", fy_invalid);
		if (fy_is_string(resets))
			row = fy_assoc(gb, row, "resets_at",
				       fy_gb_intern_string(gb,
							fy_castp(&resets, "")));
		rows = fy_append(gb, rows, row);
	}
	*out = rows;
	return fy_is_valid(rows);
}

static size_t go_write(void *ptr, size_t size, size_t nmemb, void *ud)
{
	if (size && nmemb > SIZE_MAX / size)
		return 0;
	return fyai_sub_body_add(ud, ptr, size * nmemb) ? size * nmemb : 0;
}

static void go_curl_complete(struct fyai_curl_transfer *transfer, void *ud)
{
	struct fyai_usage_request *request = ud;
	struct sub_go *go = request->state;

	go->code = fyai_curl_collect(transfer);
	curl_easy_getinfo(go->curl, CURLINFO_RESPONSE_CODE, &go->status);
	fyai_curl_transfer_destroy(transfer);
	go->xfer = NULL;
	fyai_sub_complete(request);
}

static void go_tp_start(struct fyai_tcall *call,
			const struct fyai_tcall_start *start, void *ud)
{
	struct fyai_usage_request *request = ud;
	struct sub_go *go = request->state;

	(void)call;
	go->status = start->status;
}

static size_t go_tp_body(const void *data, size_t len, void *ud)
{
	struct fyai_usage_request *request = ud;

	if (request->cancelled)
		return 0;
	return fyai_sub_body_add(request, data, len) ? len : 0;
}

static void go_tp_end(struct fyai_tcall *call,
		      const struct fyai_tcall_result *result, void *ud)
{
	struct fyai_usage_request *request = ud;
	struct sub_go *go = request->state;

	(void)call;
	go->end = result->end;
	snprintf(go->message, sizeof(go->message), "%s", result->message);
	fyai_sub_complete(request);
}

static const char *go_start_transport(struct fyai_usage_request *request,
				      const struct fyai_cfg *cfg)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct sub_go *go = request->state;
	struct fyai_transport_request rq = {
		.method = "GET",
		.accept = "application/json",
	};
	struct fyai_tcall_callbacks cb = {
		.start = go_tp_start,
		.body = go_tp_body,
		.end = go_tp_end,
		.userdata = request,
	};
	char name[FYAI_TPC_NAME_MAX];

	/* These raise their own diagnostic. */
	if (fyai_transport_ensure(ctx) ||
	    fyai_transport_ensure_usage(ctx, cfg))
		return "";
	if (!fyai_transport_profile_name(cfg, FYAI_TPC_USAGE,
					 name, sizeof(name)))
		return "this configuration has no usage endpoint profile";
	rq.profile = name;
	go->call = fyai_tclient_submit(ctx->transport->client, &rq, &cb);
	if (!go->call)
		return "cannot submit the request to the credential transport";
	go->transport = true;
	return NULL;
}

static const char *go_start_direct(struct fyai_usage_request *request,
			      const struct fyai_cfg *cfg)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct sub_go *go = request->state;
	const char *why = "out of memory";
	struct curl_slist *headers = NULL, *next;
	char src[512];
	char *owned = NULL, *header = NULL;
	const char *key;
	size_t key_len;
	CURL *curl = NULL;
	int rc;

	if (!fyai_http_url_safe(cfg->usage_url))
		return fy_gb_intern_string(gb, fy_sprintfa("provider '%s' has "
			"an invalid usage endpoint '%s'",
			cfg->provider ? cfg->provider : "?",
			cfg->usage_url ? cfg->usage_url : ""));
	key = cfg->api_key;
	if (fy_str_empty(key)) {
		if (!fyai_transport_credential_source(cfg, src, sizeof(src)))
			return fy_gb_intern_string(gb, fy_sprintfa("no API key "
				"for provider '%s'",
				cfg->provider ? cfg->provider : "?"));
		rc = fyai_cred_get(ctx->cred, src, &owned, NULL);
		if (rc || fy_str_empty(owned))
			return fy_gb_intern_string(gb, fy_sprintfa("no API key "
				"for provider '%s' (set the provider's "
				"environment variable or its api-key secret)",
				cfg->provider ? cfg->provider : "?"));
		key = owned;
	}
	key_len = strlen("Authorization: Bearer ") + strlen(key) + 1;
	header = malloc(key_len);
	if (!header)
		goto err;
	snprintf(header, key_len, "Authorization: Bearer %s", key);
	next = curl_slist_append(headers, header);
	fyai_secret_clear(header, key_len);
	free(header);
	header = NULL;
	if (!next)
		goto err;
	headers = next;
	next = curl_slist_append(headers, "Accept: application/json");
	if (!next)
		goto err;
	headers = next;
	curl = curl_easy_init();
	if (!curl) {
		why = "could not create a curl handle";
		goto err;
	}
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_URL, cfg->usage_url);
	curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, go_write);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, request);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, USAGE_TIMEOUT_S);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "fyai/" VERSION);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR,
			 !strncmp(cfg->usage_url, "http://", 7) ? "http" :
								     "https");
	curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
	go->curl = curl;
	go->xfer = fyai_curl_submit(ctx->link->pump, curl,
					 go_curl_complete, request);
	if (!go->xfer) {
		go->curl = NULL;
		why = "could not submit the request";
		goto err;
	}
	go->headers = headers;
	if (owned) {
		key_len = strlen(owned);
		fyai_secret_clear_and_free(&owned, &key_len);
	}
	return NULL;
err:
	if (owned) {
		key_len = strlen(owned);
		fyai_secret_clear_and_free(&owned, &key_len);
	}
	if (curl)
		curl_easy_cleanup(curl);
	curl_slist_free_all(headers);
	return why;
}

static const char *go_start(struct fyai_usage_request *request,
			    const struct fyai_cfg *cfg)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);

	if (ctx->transport && ctx->transport->client)
		return go_start_transport(request, cfg);
	return go_start_direct(request, cfg);
}

static const char *go_collect(struct fyai_usage_request *request,
			      struct fy_generic_builder *gb, fy_generic *rows)
{
	struct sub_go *go = request->state;
	struct fyai_provider_error perr;
	const char *body;
	char text[512];
	size_t len;

	if (go->transport) {
		switch (go->end) {
		case FYAI_TC_OK:
			break;
		case FYAI_TC_REFUSED:
			return fy_gb_intern_string(gb, fy_sprintfa("the "
				"request was refused: %s", go->message));
		case FYAI_TC_FAILED:
			return fy_gb_intern_string(gb, fy_sprintfa("the "
				"request failed: %s", go->message));
		case FYAI_TC_LOST:
			return "the credential transport is not available";
		default:
			return "the request was interrupted";
		}
	} else if (go->code != CURLE_OK) {
		return fy_gb_intern_string(gb, fy_sprintfa("the request "
			"failed: %s", curl_easy_strerror(go->code)));
	}
	body = request->body.data ? request->body.data : "";
	len = fyai_buf_pending(&request->body);
	if (go->status < 200 || go->status >= 300) {
		(void)fyai_provider_error_parse(gb, go->status, body, len,
						&perr);
		fyai_provider_error_describe(&perr, request->access_policy,
					     text, sizeof(text));
		return fy_gb_intern_string(gb, text);
	}
	if (!fyai_usage_go_parse(gb, request->provider, body, len,
				 (long long)time(NULL), rows))
		return "could not read the subscription usage response";
	return NULL;
}

static void go_cancel(struct fyai_usage_request *request)
{
	struct sub_go *go = request->state;

	if (go->xfer)
		fyai_curl_cancel(go->xfer);
	else if (go->call)
		fyai_tcall_cancel(go->call);
}

static void go_release(struct fyai_usage_request *request)
{
	struct sub_go *go = request->state;

	if (go->xfer)
		fyai_curl_transfer_destroy(go->xfer);
	if (go->call)
		fyai_tcall_destroy(go->call);
	if (go->curl)
		curl_easy_cleanup(go->curl);
	curl_slist_free_all(go->headers);
}

static bool go_serves(const struct fyai_cfg *cfg)
{
	return !fy_str_empty(cfg->usage_url);
}

static int go_target(struct fyai_ctx *ctx, const char *provider,
		     struct fyai_cfg *out)
{
	int rc;

	rc = fyai_config_usage_target(ctx->cfg, provider, out);
	/*
	 * A CLI verb does not resolve the model. Resolve it here: the active
	 * provider decides which key the request can use.
	 */
	if (rc > 0 && !ctx->cfg->provider) {
		if (fyai_config_resolve_model(ctx->cfg))
			return -1;
		rc = fyai_config_usage_target(ctx->cfg, provider, out);
	}
	return rc;
}

static const char *go_title(struct fy_generic_builder *gb, fy_generic rows)
{
	(void)gb;
	(void)rows;
	return "go";
}

const struct fyai_sub fyai_sub_go = {
	.name = "opencode-go",
	.state_size = sizeof(struct sub_go),
	.serves = go_serves,
	.target = go_target,
	.start = go_start,
	.collect = go_collect,
	.cancel = go_cancel,
	.release = go_release,
	.title = go_title,
};
