/*
 * fyai_sub_claude.c - the subscription of the Claude Code CLI
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The CLI reports the meters of its own login through its get_usage control
 * request (fyai_claude_cli.c). Under credential isolation the transport runs
 * the CLI.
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
#include "fyai_claude_cli.h"
#include "fyai_grammar.h"
#include "fyai_sub.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_cfg.h"
#include "fyai_transport_client.h"
#include "utils.h"

/* The request of the program that asks for the meters. */
#define USAGE_PROGRAM_BODY	"{\"usage\":true}"

struct sub_claude {
	struct fyai_claude_cli *cli;	/* the slot of the direct program */
	struct fyai_claude_cli_call *cli_call;
	struct fyai_tcall *call;
	bool ok;
	char message[256];
};

/*
 * The length of the window that @key names, such as "five_hour" or
 * "seven_day_opus", and its scope after the unit. 0 when the key names none.
 */
static long long usage_key_duration(const char *key, const char **scope)
{
	static const char *const numbers[] = {
		"one", "two", "three", "four", "five", "six", "seven",
		"eight", "nine", "ten", "eleven", "twelve",
	};
	static const struct {
		const char *name;
		long long seconds;
	} units[] = {
		{ "_minute", 60 }, { "_hour", 3600 }, { "_day", 86400 },
		{ "_week", 7 * 86400 },
	};
	const char *p = NULL;
	long long count = 0;
	char *end;
	size_t i, n;

	*scope = "";
	for (i = 0; i < ARRAY_SIZE(numbers); i++) {
		n = strlen(numbers[i]);
		if (!strncmp(key, numbers[i], n) && key[n] == '_') {
			count = (long long)i + 1;
			p = key + n;
			break;
		}
	}
	if (!p) {
		count = strtoll(key, &end, 10);
		p = end;
	}
	if (count <= 0 || count > 1000)
		return 0;
	for (i = 0; i < ARRAY_SIZE(units); i++) {
		n = strlen(units[i].name);
		if (strncmp(p, units[i].name, n) ||
		    (p[n] && p[n] != '_'))
			continue;
		*scope = p[n] ? p + n + 1 : "";
		return count * units[i].seconds;
	}
	return 0;
}

bool fyai_usage_claude_parse(struct fy_generic_builder *gb, const char *body,
			     size_t len, long long observed_at,
			     fy_generic *out)
{
	fy_generic doc, limits, key, meter, percent, resets, rows, row;
	const char *plan, *name, *scope;
	long long duration;
	char window[64];

	if (out)
		*out = fy_invalid;
	if (!gb || !out || !body || !len)
		return false;
	doc = fyut_parse_json_string_size(gb, body, len);
	if (!fy_is_mapping(doc) ||
	    fy_is_invalid(fy_get(doc, "rate_limits_available", fy_invalid)))
		return false;
	plan = fy_gb_intern_string(gb, fy_get(doc, "subscription_type", ""));
	if (!plan)
		return false;
	limits = fy_get(doc, "rate_limits", fy_invalid);
	rows = fy_seq_empty;
	if (fy_is_mapping(limits)) {
		/* Every meter counts: a plan can have windows of its own. */
		fy_foreach_key_value(key, meter, limits) {
			if (!fy_is_string(key) || !fy_is_mapping(meter))
				continue;
			percent = fy_get(meter, "utilization", fy_invalid);
			if (!fy_is_int(percent) && !fy_is_float(percent))
				continue;
			name = fy_castp(&key, "");
			duration = usage_key_duration(name, &scope);
			if (duration > 0) {
				fyai_sub_window_label(name, duration, window,
						   sizeof(window));
				if (*scope)
					snprintf(window + strlen(window),
						 sizeof(window) - strlen(window),
						 " %s", scope);
			} else {
				snprintf(window, sizeof(window), "%s", name);
			}
			row = fy_mapping(gb,
				"provider", "claude-code",
				"plan", plan,
				"window", fy_gb_intern_string(gb, window),
				"percent", percent,
				"observed_at", observed_at);
			if (duration > 0)
				row = fy_assoc(gb, row, "duration_s", duration);
			resets = fy_get(meter, "resets_at", fy_invalid);
			if (fy_is_string(resets))
				row = fy_assoc(gb, row, "resets_at",
					fy_gb_intern_string(gb,
						fy_castp(&resets, "")));
			rows = fy_append(gb, rows, row);
		}
	}
	*out = rows;
	return fy_is_valid(rows);
}

/* The reply is one SSE data line with the answer of the CLI. */
static size_t claude_body(const void *data, size_t len, void *ud)
{
	const char *s = data;
	size_t skip = len > 6 && !memcmp(s, "data: ", 6) ? 6 : 0;

	return fyai_sub_body_add(ud, s + skip, len - skip) ? len : 0;
}

static void claude_cli_end(enum fyai_claude_cli_end end, long status,
			   const char *error, void *ud)
{
	struct fyai_usage_request *request = ud;
	struct sub_claude *cl = request->state;

	(void)status;
	cl->ok = end == FYAI_CLAUDE_CLI_OK;
	snprintf(cl->message, sizeof(cl->message), "%s", error ? error : "");
	fyai_sub_complete(request);
}

static void claude_tp_end(struct fyai_tcall *call,
			  const struct fyai_tcall_result *result, void *ud)
{
	struct fyai_usage_request *request = ud;
	struct sub_claude *cl = request->state;

	(void)call;
	cl->ok = result->end == FYAI_TC_OK;
	snprintf(cl->message, sizeof(cl->message), "%s", result->message);
	fyai_sub_complete(request);
}

static const char *claude_start(struct fyai_usage_request *request,
				const struct fyai_cfg *cfg)
{
	struct fyai_ctx *ctx = fyai_usage_request_ctx(request);
	struct sub_claude *cl = request->state;
	struct fyai_claude_cli_callbacks cli_cb = {
		.body = claude_body,
		.end = claude_cli_end,
		.userdata = request,
	};
	struct fyai_claude_cli_opts opts = {
		.command = cfg->claude_code_command,
		.api_billing = cfg->claude_code_api_billing,
		.in_view = !fy_str_empty(cfg->view.project),
	};
	struct fyai_transport_request rq = {
		.method = "POST",
		.body = (const uint8_t *)USAGE_PROGRAM_BODY,
		.body_len = strlen(USAGE_PROGRAM_BODY),
	};
	struct fyai_tcall_callbacks cb = {
		.body = claude_body,
		.end = claude_tp_end,
		.userdata = request,
	};
	char name[FYAI_TPC_NAME_MAX];

	if (!ctx->transport || !ctx->transport->client) {
		cl->cli_call = fyai_claude_cli_submit(ctx, &cl->cli, &opts,
				USAGE_PROGRAM_BODY,
				strlen(USAGE_PROGRAM_BODY), &cli_cb);
		/* The CLI host raises its own diagnostic. */
		return cl->cli_call ? NULL : "";
	}
	if (fyai_transport_ensure(ctx))
		return "";
	if (!fyai_grammar(cfg)->cli ||
	    !fyai_transport_profile_name(cfg, FYAI_TPC_MODEL,
					 name, sizeof(name)))
		return "under credential isolation, select a claude-code "
		       "model first";
	rq.profile = name;
	cl->call = fyai_tclient_submit(ctx->transport->client, &rq, &cb);
	if (!cl->call)
		return "cannot submit the request to the credential transport";
	return NULL;
}

static const char *claude_collect(struct fyai_usage_request *request,
				  struct fy_generic_builder *gb,
				  fy_generic *rows)
{
	struct sub_claude *cl = request->state;

	if (!cl->ok)
		return fy_gb_intern_string(gb, fy_sprintfa("the Claude Code "
			"CLI failed: %s", cl->message));
	if (!fyai_usage_claude_parse(gb,
			request->body.data ? request->body.data : "",
			fyai_buf_pending(&request->body),
			(long long)time(NULL), rows))
		return "the Claude Code CLI did not report its subscription "
		       "usage";
	return NULL;
}

static void claude_cancel(struct fyai_usage_request *request)
{
	struct sub_claude *cl = request->state;

	if (cl->cli_call)
		fyai_claude_cli_cancel(cl->cli_call);
	else if (cl->call)
		fyai_tcall_cancel(cl->call);
}

static void claude_release(struct fyai_usage_request *request)
{
	struct sub_claude *cl = request->state;

	if (cl->call)
		fyai_tcall_destroy(cl->call);
	fyai_claude_cli_call_destroy(cl->cli_call);
	fyai_claude_cli_cleanup(&cl->cli);
}

static bool claude_serves(const struct fyai_cfg *cfg)
{
	return fyai_grammar(cfg)->cli && !cfg->claude_code_api_billing;
}

static int claude_target(struct fyai_ctx *ctx, const char *provider,
			 struct fyai_cfg *out)
{
	if (strcasecmp(provider, fyai_grammar_claude_code.default_provider))
		return 0;
	*out = *ctx->cfg;
	out->api_mode = fyai_grammar_claude_code.mode;
	return 1;
}

static const char *claude_title(struct fy_generic_builder *gb, fy_generic rows)
{
	return fy_gb_intern_string(gb,
		fy_get(fy_get_at(rows, 0), "plan", "claude"));
}

const struct fyai_sub fyai_sub_claude = {
	.name = "claude-code",
	.state_size = sizeof(struct sub_claude),
	.serves = claude_serves,
	.target = claude_target,
	.start = claude_start,
	.collect = claude_collect,
	.cancel = claude_cancel,
	.release = claude_release,
	.title = claude_title,
};
