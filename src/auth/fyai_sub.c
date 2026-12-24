/*
 * fyai_sub.c - provider subscriptions and their usage meters
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The lookup of the subscription backends, the life of a query, the
 * presentation of the meters and the footer of a session, which refreshes the
 * meters of the active subscription at most every few minutes.
 */

#define FYAI_MODULE FYAIEM_AUTH

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_session.h"
#include "fyai_sub.h"
#include "utils.h"

/* A usage reply is small; refuse a runaway one. */
#define USAGE_BODY_MAX		(1024 * 1024)
/* The age at which the footer asks again, and after a failure. */
#define FOOTER_TTL_S		120
#define FOOTER_RETRY_S		600

/* In the order that a configuration or a provider name is tried. */
static const struct fyai_sub *const subs[] = {
	&fyai_sub_claude,
	&fyai_sub_chatgpt,
	&fyai_sub_go,
};

const struct fyai_sub *fyai_sub_of(const struct fyai_cfg *cfg)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(subs); i++)
		if (subs[i]->serves(cfg))
			return subs[i];
	return NULL;
}

int fyai_sub_for_provider(struct fyai_ctx *ctx, const char *provider,
			  struct fyai_cfg *out, const struct fyai_sub **subp)
{
	size_t i;
	int rc;

	*subp = NULL;
	for (i = 0; i < ARRAY_SIZE(subs); i++) {
		rc = subs[i]->target(ctx, provider, out);
		if (rc < 0)
			return -1;
		if (rc) {
			*subp = subs[i];
			return 1;
		}
	}
	return 0;
}

bool fyai_sub_body_add(struct fyai_usage_request *request, const void *data,
		       size_t len)
{
	if (len > USAGE_BODY_MAX - fyai_buf_pending(&request->body))
		return false;
	return !fyai_buf_append_data(&request->body, data, len);
}

void fyai_sub_complete(struct fyai_usage_request *request)
{
	if (request->done)
		return;
	request->done = true;
	if (request->complete)
		request->complete(request, request->userdata);
}

/* A request of @sub that started, or NULL with the reason in @whyp. */
static struct fyai_usage_request *
usage_start(struct fyai_ctx *ctx, const struct fyai_sub *sub,
	    const struct fyai_cfg *cfg, fyai_usage_complete_fn complete,
	    void *userdata, const char **whyp)
{
	struct fyai_usage_request *request;

	*whyp = "out of memory";
	request = calloc(1, sizeof(*request));
	if (!request)
		return NULL;
	request->ctx = ctx;
	request->sub = sub;
	request->complete = complete;
	request->userdata = userdata;
	request->provider = cfg->provider;
	request->access_policy = cfg->access_policy;
	request->state = calloc(1, sub->state_size ? sub->state_size : 1);
	if (request->state)
		*whyp = sub->start(request, cfg);
	if (*whyp) {
		fyai_usage_destroy(request);
		return NULL;
	}
	return request;
}

struct fyai_usage_request *
fyai_usage_submit(struct fyai_ctx *ctx, const struct fyai_sub *sub,
		  const struct fyai_cfg *cfg,
		  fyai_usage_complete_fn complete, void *userdata)
{
	struct fyai_usage_request *request;
	const char *why;

	request = usage_start(ctx, sub, cfg, complete, userdata, &why);
	/* A query with a fallback says nothing: the caller has another answer. */
	if (!request && !sub->recorded_fallback && *why)
		fyai_error(ctx, "usage: %s", why);
	return request;
}

bool fyai_usage_done(const struct fyai_usage_request *request)
{
	return request && request->done;
}

bool fyai_usage_fallback(const struct fyai_usage_request *request)
{
	return request && !request->cancelled &&
	       request->sub->recorded_fallback;
}

int fyai_usage_collect(struct fyai_usage_request *request,
		       struct fy_generic_builder *gb, fy_generic *out)
{
	struct fyai_ctx *ctx;
	const char *why;

	if (!request || !out)
		return -1;
	*out = fy_invalid;
	ctx = fyai_usage_request_ctx(request);
	if (!request->done)
		why = "the request has not finished";
	else if (request->cancelled)
		why = "the request was interrupted";
	else
		why = request->sub->collect(request, gb, out);
	if (!why)
		return 0;
	if (request->cancelled || !request->sub->recorded_fallback)
		fyai_error(ctx, "usage: %s", why);
	return -1;
}

void fyai_usage_cancel(struct fyai_usage_request *request)
{
	if (!request || request->done)
		return;
	request->cancelled = true;
	/* The completion can destroy the request: touch it no more. */
	request->sub->cancel(request);
}

void fyai_usage_destroy(struct fyai_usage_request *request)
{
	if (!request)
		return;
	if (request->state)
		request->sub->release(request);
	free(request->state);
	fyai_buf_free(&request->body);
	free(request);
}

void fyai_sub_window_label(const char *window, long long duration,
			       char *out, size_t size)
{
	if (duration == 7 * 86400)
		snprintf(out, size, "wk");
	else if (duration > 0 && !(duration % 86400))
		snprintf(out, size, "%lldd", duration / 86400);
	else if (duration > 0 && !(duration % 3600))
		snprintf(out, size, "%lldh", duration / 3600);
	else if (duration > 0)
		snprintf(out, size, "%lldm", duration / 60);
	else
		snprintf(out, size, "%s", !strcmp(window, "monthly") ? "mo" :
							      window);
}

/* The time of an RFC 3339 stamp, or -1. */
static long long usage_time_parse(const char *s)
{
	struct tm tm = { 0 };
	int n = 0, hours, minutes;
	long long at;
	char sign;

	if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d%n", &tm.tm_year, &tm.tm_mon,
			 &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec,
			 &n) != 6 || !n)
		return -1;
	tm.tm_year -= 1900;
	tm.tm_mon--;
	at = (long long)timegm(&tm);
	s += n;
	if (*s == '.')
		for (s++; *s >= '0' && *s <= '9'; s++)
			;
	if (!strcmp(s, "Z"))
		return at;
	if (sscanf(s, "%c%2d:%2d", &sign, &hours, &minutes) != 3 ||
	    (sign != '+' && sign != '-'))
		return -1;
	return at - (sign == '+' ? 1 : -1) * (hours * 3600LL + minutes * 60);
}

static void usage_left_format(long long left, char *out, size_t size)
{
	if (left < 0)
		left = 0;
	if (left >= 86400)
		snprintf(out, size, "%lldd %lldh", left / 86400,
			 left % 86400 / 3600);
	else if (left >= 3600)
		snprintf(out, size, "%lldh %02lldm", left / 3600,
			 left % 3600 / 60);
	else
		snprintf(out, size, "%lldm", (left + 59) / 60);
}

bool fyai_usage_reset_format(const char *resets_at, long long now,
			     char *out, size_t size)
{
	struct tm at_tm, now_tm;
	char when[64], left[48];
	long long at;
	time_t t;

	at = usage_time_parse(resets_at);
	if (at < 0)
		return false;
	t = (time_t)at;
	if (!localtime_r(&t, &at_tm))
		return false;
	t = (time_t)now;
	if (!localtime_r(&t, &now_tm))
		return false;
	if (!strftime(when, sizeof(when),
		      at_tm.tm_year == now_tm.tm_year &&
		      at_tm.tm_yday == now_tm.tm_yday ?
		      "%H:%M %Z" : "%a %d %b %H:%M %Z", &at_tm))
		return false;
	/* A time that passed has nothing left to count down. */
	if (at <= now) {
		snprintf(out, size, "%s", when);
		return true;
	}
	usage_left_format(at - now, left, sizeof(left));
	snprintf(out, size, "%s (in %s)", when, left);
	return true;
}

fy_generic fyai_usage_localize(struct fy_generic_builder *gb, fy_generic rows,
			       long long now)
{
	fy_generic row, out;
	char text[128];

	out = fy_seq_empty;
	fy_foreach(row, rows) {
		if (fyai_usage_reset_format(fy_get(row, "resets_at", ""), now,
					    text, sizeof(text)))
			row = fy_assoc(gb, row, "resets",
				       fy_gb_intern_string(gb, text));
		out = fy_append(gb, out, row);
	}
	return out;
}

void fyai_usage_footer_format(const char *title, fy_generic rows,
			      char *out, size_t size)
{
	fy_generic row;
	double percent;
	char label[64];
	size_t n;

	n = snprintf(out, size, " \u00b7 %s", title);
	fy_foreach(row, rows) {
		percent = fy_number(fy_get(row, "percent", fy_invalid), -1.0);
		if (percent < 0.0 || n >= size)
			continue;
		/* A scoped window of Claude is named already. */
		if (strchr(fy_get(row, "window", "?"), ' '))
			snprintf(label, sizeof(label), "%s",
				 fy_get(row, "window", "?"));
		else
			fyai_sub_window_label(fy_get(row, "window", "?"),
					   fy_get(row, "duration_s", 0LL),
					   label, sizeof(label));
		n += snprintf(out + n, size - n, " %s %.0f%%", label, percent);
	}
}

/* ---- the footer field ------------------------------------------------- */

struct fyai_sub_footer_state {
	pid_t owner;		/* a forked child must not touch the request */
	struct fyai_usage_request *request;
	const struct fyai_sub *sub;
	long long next_at;	/* when the field is stale */
	char text[160];
};

/* The field of a subscription with no meters. */
static void footer_plan(struct fyai_ctx *ctx, struct fyai_sub_footer_state *st)
{
	snprintf(st->text, sizeof(st->text), " \u00b7 %s",
		 st->sub->plan(ctx, fyai_ctx_transient_gb(ctx)));
}

static void footer_complete(struct fyai_usage_request *request, void *userdata)
{
	struct fyai_sub_footer_state *st = userdata;
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct fy_generic_builder *gb;
	fy_generic rows = fy_invalid;

	if (request->cancelled)
		return;
	gb = fyai_ctx_transient_gb(ctx);
	/* A background refresh raises no diagnostic. */
	if (request->sub->collect(request, gb, &rows)) {
		st->next_at = (long long)time(NULL) + FOOTER_RETRY_S;
		if (!request->sub->plan)
			return;
		footer_plan(ctx, st);
	} else {
		fyai_usage_footer_format(request->sub->title(gb, rows), rows,
					 st->text, sizeof(st->text));
	}
	fyai_session_banner_update(ctx);
}

const char *fyai_sub_footer(struct fyai_ctx *ctx)
{
	struct fyai_sub_footer_state *st = ctx->sub_footer;
	struct fyai_usage_request *old;
	const struct fyai_sub *sub;
	long long now = (long long)time(NULL);
	const char *why;

	sub = fyai_sub_of(ctx->cfg);
	/* A forked worker leaves the request of its parent, and has its own. */
	if (st && st->owner != getpid()) {
		ctx->sub_footer = NULL;
		free(st);
		st = NULL;
	}
	if (!st) {
		if (!sub)
			return "";
		st = calloc(1, sizeof(*st));
		if (!st)
			return "";
		st->owner = getpid();
		ctx->sub_footer = st;
	}
	if (st->sub != sub) {
		fyai_usage_cancel(st->request);
		fyai_usage_destroy(st->request);
		st->request = NULL;
		st->sub = sub;
		st->next_at = 0;
		st->text[0] = '\0';
	}
	if (!sub || now < st->next_at || (st->request && !st->request->done))
		return st->text;
	st->next_at = now + FOOTER_TTL_S;
	/* The plan names the subscription until it reports its meters. */
	if (sub->plan && !st->text[0])
		footer_plan(ctx, st);
	/* A finished request is released here, outside its own callback. */
	old = st->request;
	st->request = NULL;
	fyai_usage_destroy(old);
	st->request = usage_start(ctx, sub, ctx->cfg, footer_complete, st, &why);
	if (!st->request)
		st->next_at = now + FOOTER_RETRY_S;
	return st->text;
}

void fyai_sub_release(struct fyai_ctx *ctx)
{
	struct fyai_sub_footer_state *st = ctx->sub_footer;

	if (!st)
		return;
	ctx->sub_footer = NULL;
	if (st->owner == getpid()) {
		fyai_usage_cancel(st->request);
		fyai_usage_destroy(st->request);
	}
	free(st);
}
