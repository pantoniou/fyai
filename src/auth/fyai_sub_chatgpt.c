/*
 * fyai_sub_chatgpt.c - the ChatGPT subscription
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * fyai's own sign-in cannot read the limits of the plan. The Codex CLI can
 * report those of its login (fyai_codex_cli.c); they count only when it is
 * signed in with the email of fyai's login. Without them the plan of the
 * login is what there is to show.
 */

#define FYAI_MODULE FYAIEM_AUTH

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "fyai.h"
#include "fyai_auth.h"
#include "fyai_codex_cli.h"
#include "fyai_grammar.h"
#include "fyai_sub.h"
#include "fyai_transport_client.h"
#include "utils.h"

struct sub_chatgpt {
	struct fyai_codex_query *query;
};

/* The primary and the secondary window of one limit of Codex. */
static fy_generic usage_codex_limit(struct fy_generic_builder *gb,
				    fy_generic rows, fy_generic limit,
				    const char *plan, const char *scope,
				    long long observed_at)
{
	static const char *const keys[] = { "primary", "secondary" };
	fy_generic meter, percent, row;
	long long duration, resets;
	char window[96], stamp[32];
	struct tm tm;
	time_t t;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		meter = fy_get(limit, keys[i], fy_invalid);
		percent = fy_get(meter, "usedPercent", fy_invalid);
		if (!fy_is_int(percent) && !fy_is_float(percent))
			continue;
		duration = fy_get(meter, "windowDurationMins", 0LL) * 60;
		fyai_sub_window_label(keys[i], duration, window, sizeof(window));
		if (*scope)
			snprintf(window + strlen(window),
				 sizeof(window) - strlen(window), " %s", scope);
		row = fy_mapping(gb,
			"provider", "openai",
			"plan", plan,
			"window", fy_gb_intern_string(gb, window),
			"percent", percent,
			"observed_at", observed_at);
		if (duration > 0)
			row = fy_assoc(gb, row, "duration_s", duration);
		resets = fy_get(meter, "resetsAt", 0LL);
		t = (time_t)resets;
		if (resets > 0 && gmtime_r(&t, &tm) &&
		    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm))
			row = fy_assoc(gb, row, "resets_at",
				       fy_gb_intern_string(gb, stamp));
		rows = fy_append(gb, rows, row);
	}
	return rows;
}

bool fyai_usage_codex_parse(struct fy_generic_builder *gb, const char *body,
			    size_t len, long long observed_at,
			    fy_generic *out)
{
	fy_generic doc, main_limit, id, limit, rows;
	const char *plan, *name;

	if (out)
		*out = fy_invalid;
	if (!gb || !out || !body || !len)
		return false;
	doc = parse_json_string_size(gb, body, len);
	main_limit = fy_get(doc, "rateLimits", fy_invalid);
	if (!fy_is_mapping(main_limit))
		return false;
	plan = fy_gb_intern_string(gb, fy_get(main_limit, "planType", ""));
	if (!plan)
		return false;
	rows = usage_codex_limit(gb, fy_seq_empty, main_limit, plan, "",
				 observed_at);
	/* A plan can have further limits, of a model or a feature. */
	fy_foreach_key_value(id, limit,
			     fy_get(doc, "rateLimitsByLimitId", fy_map_empty)) {
		if (fy_equal(id, fy_get(main_limit, "limitId", "codex")))
			continue;
		name = fy_get(limit, "limitName", "");
		if (!*name)
			name = fy_castp(&id, "");
		rows = usage_codex_limit(gb, rows, limit, plan, name,
					 observed_at);
	}
	*out = rows;
	return fy_is_valid(rows) && fy_len(rows);
}

static void chatgpt_done(void *ud)
{
	fyai_sub_complete(ud);
}

static const char *chatgpt_start(struct fyai_usage_request *request,
				 const struct fyai_cfg *cfg)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct sub_chatgpt *gpt = request->state;

	(void)cfg;
	/* An isolated session starts no program that holds a login. */
	if (ctx->transport && ctx->transport->client)
		return "no program with a login runs under credential isolation";
	if (fy_str_empty(fy_get(fyai_auth_status_data(ctx,
			fyai_ctx_transient_gb(ctx), true), "email", "")))
		return "not signed in";
	gpt->query = fyai_codex_query_start(ctx, chatgpt_done, request);
	return gpt->query ? NULL : "cannot start the Codex CLI";
}

static const char *chatgpt_collect(struct fyai_usage_request *request,
				   struct fy_generic_builder *gb,
				   fy_generic *rows)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct sub_chatgpt *gpt = request->state;
	const char *body, *theirs, *ours;

	body = fyai_codex_query_limits(gpt->query);
	theirs = fyai_codex_query_email(gpt->query);
	if (!body || fy_str_empty(theirs))
		return "the Codex CLI reported no limits";
	ours = fy_get(fyai_auth_status_data(ctx, gb, true), "email", "");
	if (strcasecmp(ours, theirs))
		return "the Codex CLI is signed in to another account";
	if (!fyai_usage_codex_parse(gb, body, strlen(body),
				    (long long)time(NULL), rows))
		return "cannot read the limits that the Codex CLI reported";
	return NULL;
}

/* A query has no request to stop: end its program and complete. */
static void chatgpt_cancel(struct fyai_usage_request *request)
{
	struct sub_chatgpt *gpt = request->state;

	fyai_codex_query_destroy(gpt->query);
	gpt->query = NULL;
	fyai_sub_complete(request);
}

static void chatgpt_release(struct fyai_usage_request *request)
{
	struct sub_chatgpt *gpt = request->state;

	fyai_codex_query_destroy(gpt->query);
}

static bool chatgpt_serves(const struct fyai_cfg *cfg)
{
	return cfg->chatgpt_auth;
}

static int chatgpt_target(struct fyai_ctx *ctx, const char *provider,
			  struct fyai_cfg *out)
{
	if (strcasecmp(provider, "openai"))
		return 0;
	*out = *ctx->cfg;
	out->chatgpt_auth = true;
	return 1;
}

static const char *chatgpt_title(struct fy_generic_builder *gb,
				 fy_generic rows)
{
	return fy_gb_intern_string(gb, fy_sprintfa("chatgpt %s",
		fy_get(fy_get_at(rows, 0), "plan", "")));
}

static const char *chatgpt_plan(struct fyai_ctx *ctx,
				struct fy_generic_builder *gb)
{
	const char *plan;

	plan = fy_get(fyai_auth_status_data(ctx, gb, true), "plan", "");
	/* The plan of the login can name ChatGPT itself. */
	if (strcasestr(plan, "chatgpt"))
		return fy_gb_intern_string(gb, plan);
	return fy_gb_intern_string(gb, fy_sprintfa("chatgpt%s%s",
						   *plan ? " " : "", plan));
}

const struct fyai_sub fyai_sub_chatgpt = {
	.name = "chatgpt",
	.state_size = sizeof(struct sub_chatgpt),
	.recorded_fallback = true,
	.serves = chatgpt_serves,
	.target = chatgpt_target,
	.start = chatgpt_start,
	.collect = chatgpt_collect,
	.cancel = chatgpt_cancel,
	.release = chatgpt_release,
	.title = chatgpt_title,
	.plan = chatgpt_plan,
};
