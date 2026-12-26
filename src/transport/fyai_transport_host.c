/*
 * fyai_transport_host.c - what fyai gives the credential transport server
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A program profile holds its own login: no credential is resolved here.
 */

#define FYAI_MODULE FYAIEM_STREAM

#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_claude_cli.h"
#include "fyai_codex_cli.h"
#include "fyai_log.h"
#include "fyai_sub.h"
#include "fyai_transport_host.h"

/* The program session of one channel: the CLI keeps the address of the slot. */
struct program_session {
	struct fyai_claude_cli *claude;
};

struct program_call {
	struct fyai_ctx *ctx;
	struct fyai_claude_cli_call *claude;
	struct fyai_codex_query *codex;	/* a limits query */
	struct fyai_transport_program_cb cb;
	bool cancelled;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *program_call_ctx(const struct program_call *call)
{
	return call->ctx;
}

static size_t claude_body(const void *data, size_t len, void *ud)
{
	struct program_call *call = ud;

	return call->cb.body(data, len, call->cb.userdata);
}

static void claude_end(enum fyai_claude_cli_end end, long status,
		       const char *error, void *ud)
{
	struct program_call *call = ud;
	enum fyai_transport_program_end how = FYAI_TPE_FAILED;

	switch (end) {
	case FYAI_CLAUDE_CLI_OK:
		how = FYAI_TPE_OK;
		break;
	case FYAI_CLAUDE_CLI_CANCELLED:
		how = FYAI_TPE_CANCELLED;
		break;
	case FYAI_CLAUDE_CLI_LOST:
		how = FYAI_TPE_LOST;
		break;
	case FYAI_CLAUDE_CLI_FAILED:
		how = FYAI_TPE_FAILED;
		break;
	}
	call->cb.end(how, status, error, call->cb.userdata);
}

/* Answer with the limits only: the agent gets no channel to the program. */
static void codex_done(void *ud)
{
	struct program_call *call = ud;
	const char *body = NULL, *why;

	if (call->cancelled) {
		call->cb.end(FYAI_TPE_CANCELLED, 0, "cancelled", call->cb.userdata);
		return;
	}
	why = fyai_sub_chatgpt_limits(program_call_ctx(call), call->codex,
				      fyai_ctx_transient_gb(program_call_ctx(call)),
				      &body);
	if (!why && !call->cb.body(body, strlen(body), call->cb.userdata))
		why = "out of memory";
	call->cb.end(why ? FYAI_TPE_FAILED : FYAI_TPE_OK, 0, why,
		     call->cb.userdata);
}

/* The diagnostic is the answer of the agent, not of the transport. */
static char *program_why(struct fyai_ctx *ctx)
{
	char *why = fyai_diag_string(fyai_ctx_diag(ctx));

	fyai_diag_reset(fyai_ctx_diag(ctx));
	return why;
}

static void *program_submit(void *userdata, void **sessionp,
			    const struct fyai_transport_profile *pr,
			    const void *body, size_t len,
			    const struct fyai_transport_program_cb *cb,
			    char **why)
{
	struct fyai_ctx *ctx = userdata;
	struct program_session *session = *sessionp;
	struct fyai_claude_cli_opts opts = {
		.command = pr->program,
		.api_billing = pr->api_billing,
	};
	struct fyai_claude_cli_callbacks claude_cb;
	struct program_call *call;

	*why = NULL;
	call = calloc(1, sizeof(*call));
	if (!call)
		return NULL;
	call->ctx = ctx;
	call->cb = *cb;

	if (pr->codex_limits) {
		call->codex = fyai_codex_query_start(ctx, codex_done, call);
		if (call->codex)
			return call;
		fyai_diag_reset(fyai_ctx_diag(ctx));
		*why = strdup("cannot start the Codex CLI");
		goto err;
	}

	if (!session) {
		session = calloc(1, sizeof(*session));
		if (!session)
			goto err;
		*sessionp = session;
	}
	claude_cb = (struct fyai_claude_cli_callbacks) {
		.body = claude_body, .end = claude_end, .userdata = call,
	};
	call->claude = fyai_claude_cli_submit(ctx, &session->claude, &opts,
					      body, len, &claude_cb);
	if (call->claude)
		return call;
	*why = program_why(ctx);
err:
	free(call);
	return NULL;
}

static void program_cancel(void *userdata, void *handle)
{
	struct program_call *call = handle;

	(void)userdata;
	call->cancelled = true;
	if (call->claude)
		fyai_claude_cli_cancel(call->claude);
	else
		fyai_codex_query_cancel(call->codex);
}

static void program_destroy(void *userdata, void *handle)
{
	struct program_call *call = handle;

	(void)userdata;
	fyai_claude_cli_call_destroy(call->claude);
	fyai_codex_query_destroy(call->codex);
	free(call);
}

static void program_exchange_end(void *userdata, void **sessionp)
{
	struct program_session *session = *sessionp;

	(void)userdata;
	if (session)
		fyai_claude_cli_exchange_end(&session->claude);
}

static void program_release(void *userdata, void **sessionp)
{
	struct program_session *session = *sessionp;

	(void)userdata;
	if (!session)
		return;
	fyai_claude_cli_release(&session->claude);
	free(session);
	*sessionp = NULL;
}

static const struct fyai_transport_program_ops program_ops = {
	.submit = program_submit,
	.cancel = program_cancel,
	.destroy = program_destroy,
	.exchange_end = program_exchange_end,
	.release = program_release,
};

/* The logs. */

static struct fy_generic_builder *tap_gb(struct fyai_ctx *ctx)
{
	return ctx->transient->gb ? ctx->transient->gb : ctx->cfg->gb;
}

static unsigned int tap_wants(void *userdata)
{
	const struct fyai_ctx *ctx = userdata;
	const struct fyai_cfg *cfg = ctx->cfg;
	unsigned int want = 0;

	if (cfg->transport_logging)
		want |= FYAI_TAP_TRANSPORT;
	if (cfg->wire_logging) {
		want |= FYAI_TAP_WIRE;
		/* The wire log keeps the redaction setting of the user. */
		if (!cfg->whitewash_api_keys)
			want |= FYAI_TAP_WIRE_RAW;
	}
	return want;
}

static void tap_event(void *userdata, uint64_t id, uint64_t request,
		      const char *event, const char *detail)
{
	struct fyai_ctx *ctx = userdata;
	fy_generic doc;

	doc = fy_mapping(tap_gb(ctx), "kind", "transport", "event", event,
			 "t_ms", (long long)fyai_event_now_ms(),
			 "exec", (long long)id, "request", (long long)request,
			 "detail", detail);
	(void)fyai_log_generic(ctx, "transport", doc);
}

static void tap_wire(void *userdata, const char *type, const char *data,
		     size_t size)
{
	struct fyai_ctx *ctx = userdata;
	fy_generic doc;

	doc = fy_mapping(tap_gb(ctx), "kind", "curl", "type", type,
			 "data", fy_string_size(data, size));
	(void)fyai_log_generic(ctx, "wire", doc);
}

static void tap_traffic(void *userdata, uint64_t id, uint64_t request,
			const char *type, const char *data, size_t size)
{
	struct fyai_ctx *ctx = userdata;
	fy_generic doc;

	doc = fy_mapping(tap_gb(ctx), "kind", "transport-wire", "type", type,
			 "exec", (long long)id, "request", (long long)request,
			 "data", fy_string_size(data, size));
	(void)fyai_log_generic(ctx, "transport", doc);
}

static const struct fyai_transport_tap tap = {
	.wants = tap_wants,
	.event = tap_event,
	.wire = tap_wire,
	.traffic = tap_traffic,
};

struct fyai_transport_server *
fyai_transport_host_server_create(struct fyai_ctx *ctx,
				  struct fyai_transport_registry *reg,
				  fyai_transport_cred_fn cred, void *cred_userdata,
				  fyai_transport_log_fn log, void *log_userdata)
{
	struct fyai_transport_server_cfg cfg = {
		.el = fyai_ctx_loop(ctx),
		.diag = fyai_ctx_diag(ctx),
		.pump = ctx->link->pump,
		.tap = &tap,
		.tap_userdata = ctx,
		.program = &program_ops,
		.program_userdata = ctx,
	};

	fyai_error_check(ctx, cfg.el, err,
			 "could not create the transport event loop");
	return fyai_transport_server_create(&cfg, reg, cred, cred_userdata,
					    log, log_userdata);
err:
	return NULL;
}
