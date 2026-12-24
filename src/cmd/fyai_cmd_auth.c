/*
 * fyai_cmd_auth.c - handlers of the auth command
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_auth.h"
#include "fyai_catalog.h"
#include "fyai_config.h"
#include "fyai_grammar.h"
#include "fyai_tools.h"
#include "fyai_transport_boot.h"
#include "fyai_ui.h"
#include "fyai_sink.h"
#include "fyai_session.h"
#include "fyai_sub.h"

#define FYAI_MODULE FYAIEM_AUTH

static int auth_provider(struct fyai_cmd_call *call)
{
	const char *provider = fyai_cmd_arg_str(call, "provider");

	fyai_error_check(fyai_cmd_call_ctx(call), provider && !strcmp(provider, "openai"),
			 err, "provider '%s' is not supported yet",
			 provider ? provider : "");
	return 0;
err:
	return -1;
}

/*
 * An isolated image never loads the login store: the transport runs the
 * command, and this image presents what it returns.
 */
static int auth_forward(struct fyai_cmd_call *call, const char *sub,
			fy_generic *data)
{
	const char *words[3] = { "auth", fyai_cmd_arg_str(call, "provider"), sub };

	return fyai_transport_command((fyai_cmd_call_ctx(call))->transport, call->gb, words, 3,
				      (int)call->format, data);
}

/*
 * The login and the health of the credentials. info, and a machine format,
 * add the details of the account.
 */
int fyai_cmd_auth_status(struct fyai_cmd_call *call, fy_generic *result)
{
	bool detail;

	if (auth_provider(call))
		return -1;
	detail = fy_equal(fy_get(call->def, "command", fy_invalid), "info") ||
		 call->format != FYAI_CMD_OUT_MARKDOWN;
	if (fyai_cmd_call_ctx(call)->transport->client) {
		fy_generic data;

		if (auth_forward(call, detail ? "info" : "status", &data))
			return -1;
		*result = fyai_auth_status_overlay(fyai_cmd_call_ctx(call), call->gb, data);
		return fy_is_valid(*result) ? 0 : -1;
	}
	*result = fyai_auth_status_data(fyai_cmd_call_ctx(call), call->gb, detail);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "auth: cannot read the status");
	return 0;
err:
	return -1;
}

/*
 * The recorded usage: what there is without meters. @chatgpt adds the plan
 * settings of that subscription; the catalogue entry of a provider billed by
 * key can name the provider of the subscription.
 */
static int auth_usage_recorded(struct fyai_cmd_call *call,
			       const char *provider, bool chatgpt,
			       fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic cat, prov, other;
	const char *name, *text;
	int rc;

	rc = fyai_auth_usage(ctx, call->gb, chatgpt, result);
	if (rc || chatgpt || !provider)
		return rc;
	cat = fyai_catalog_effective(ctx->bstate->catalog, ctx->cfg->gb);
	prov = fyai_catalog_provider(cat, provider);
	other = fy_get(prov, "usage_provider", fy_invalid);
	name = fy_castp(&other, "");
	if (!*name)
		return 0;
	text = fy_sprintfa("An API key has no subscription limits; for a "
			   "subscription use `auth %s usage`", name);
	*result = fy_assoc(call->gb, *result, "message", text);
	return 0;
}

static void auth_usage_complete(struct fyai_usage_request *request,
				void *userdata)
{
	struct fyai_cmd_call *call = userdata;
	fy_generic meters;
	int rc;

	if (!fyai_usage_done(request))
		return;
	rc = fyai_usage_collect(request, call->gb, &meters);
	/* Without meters, show what fyai recorded, when the subscription says so. */
	if (rc && fyai_usage_fallback(request)) {
		rc = auth_usage_recorded(call, NULL, true, &meters);
		fyai_cmd_done(call, rc ? -1 : 0, rc ? fy_invalid : meters);
		return;
	}
	if (!rc)
		meters = fyai_usage_localize(call->gb, meters,
					     (long long)time(NULL));
	fyai_cmd_done(call, rc ? -1 : 0, rc ? fy_invalid : meters);
}

static void auth_usage_cancel(struct fyai_cmd_call *call)
{
	fyai_usage_cancel(call->priv);
}

static void auth_usage_cleanup(struct fyai_cmd_call *call)
{
	fyai_usage_destroy(call->priv);
	call->priv = NULL;
}

static int auth_usage_fetch(struct fyai_cmd_call *call,
			    const struct fyai_sub *sub,
			    const struct fyai_cfg *target, fy_generic *result)
{
	struct fyai_usage_request *request;

	request = fyai_usage_submit(fyai_cmd_call_ctx(call), sub, target,
				    auth_usage_complete, call);
	if (!request)
		return sub->recorded_fallback ?
		       auth_usage_recorded(call, NULL, true, result) : -1;
	call->priv = request;
	call->cleanup = auth_usage_cleanup;
	call->cancel = auth_usage_cancel;
	if (fyai_usage_done(request)) {
		auth_usage_complete(request, call);
		*result = call->result;
		return call->rc;
	}
	return FYAI_CMD_PENDING;
}

/*
 * Report the usage of a subscription, or the recorded usage. `auth PROVIDER
 * usage` names the provider; the session `/usage` command follows the
 * selected model.
 */
int fyai_cmd_auth_usage(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *provider = fyai_cmd_arg_str(call, "provider");
	const struct fyai_sub *sub;
	struct fyai_cfg target;
	fy_generic cat;
	int rc;

	if (provider) {
		rc = fyai_sub_for_provider(ctx, provider, &target, &sub);
		if (rc < 0)
			return -1;
		/* A provider of the catalogue can have no subscription. */
		if (!rc) {
			cat = fyai_catalog_effective(ctx->bstate->catalog,
						     ctx->cfg->gb);
			if (fy_is_invalid(fyai_catalog_provider(cat,
							       provider)) &&
			    auth_provider(call))
				return -1;
		}
	} else {
		target = *ctx->cfg;
		sub = fyai_sub_of(ctx->cfg);
	}
	if (!sub)
		return auth_usage_recorded(call,
				provider ? provider : ctx->cfg->provider,
				false, result);
	return auth_usage_fetch(call, sub, &target, result);
}

static int auth_session_refresh(struct fyai_cmd_call *call)
{
	return call->surface == FYAI_CMD_SESSION ?
		fyai_session_refresh_credentials(fyai_cmd_call_ctx(call)) : 0;
}

static void auth_logout_complete(struct fyai_auth_logout_request *request,
				 void *userdata)
{
	struct fyai_cmd_call *call = userdata;
	int rc;

	if (!fyai_auth_logout_done(request))
		return;
	rc = fyai_auth_logout_collect(request);
	if (!rc)
		rc = auth_session_refresh(call);
	fyai_cmd_done(call, rc ? -1 : 0,
		      rc ? fy_invalid : fy_mapping(call->gb, "logged_out", true));
}

static void auth_logout_cancel(struct fyai_cmd_call *call)
{
	fyai_auth_logout_cancel(call->priv);
}

/* The request outlives its completion callback; release it with the call. */
static void auth_logout_cleanup(struct fyai_cmd_call *call)
{
	fyai_auth_logout_destroy(call->priv);
	call->priv = NULL;
}

int fyai_cmd_auth_logout(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_auth_logout_request *request;

	if (auth_provider(call))
		return -1;
	if (fyai_cmd_call_ctx(call)->transport->client) {
		fy_generic data;

		if (auth_forward(call, "logout", &data) || auth_session_refresh(call))
			return -1;
		*result = fy_mapping(call->gb, "logged_out", true);
		return 0;
	}
	request = fyai_auth_logout_submit((fyai_cmd_call_ctx(call))->cred, auth_logout_complete,
					  call);
	if (!request)
		return -1;
	call->priv = request;
	call->cleanup = auth_logout_cleanup;
	/* A logout with nothing to revoke has completed already. */
	if (call->done) {
		*result = call->result;
		return call->rc;
	}
	call->cancel = auth_logout_cancel;
	return FYAI_CMD_PENDING;
}

static void auth_login_complete(struct fyai_auth_login_request *request,
				void *userdata)
{
	struct fyai_cmd_call *call = userdata;
	int rc;

	if (!fyai_auth_login_done(request))
		return;
	rc = fyai_auth_login_collect(request);
	if (rc)
		fyai_error(fyai_cmd_call_ctx(call), "login failed");
	else
		rc = auth_session_refresh(call);
	fyai_cmd_done(call, rc ? -1 : 0,
		      rc ? fy_invalid : fy_mapping(call->gb, "login", true));
}

static void auth_login_cancel(struct fyai_cmd_call *call)
{
	fyai_auth_login_cancel(call->priv);
}

/* The request outlives its completion callback; release it with the call. */
static void auth_login_cleanup(struct fyai_cmd_call *call)
{
	fyai_auth_login_destroy(call->priv);
	call->priv = NULL;
}

/*
 * Browser authorization runs on the event loop. A manual callback uses the
 * same state machine after it reads the complete redirect URL.
 */
static void auth_login_input(struct fyai_cmd_call *call, const char *line)
{
	if (fyai_auth_login_redirect(call->priv, line))
		fyai_ui_diag_drain(fyai_cmd_call_ctx(call), "error");
}

/*
 * The login of an isolated run is a program of its own. It receives the
 * tokens of the sign-in, and the image of a run holds none: the transport
 * reads the store that the program writes. The tile is its terminal, so the
 * URL, the browser and a pasted redirect belong to it.
 */
struct auth_child {
	struct fyai_cmd_call *call;
	struct fyai_shell_session *session;
};

static void auth_child_exited(void *userdata, int exit_code, int signal)
{
	struct auth_child *child = userdata;
	struct fyai_cmd_call *call = child->call;
	int rc = -1;

	child->session = NULL;
	if (exit_code || signal)
		fyai_error(fyai_cmd_call_ctx(call), "login failed; its output is in its tile");
	else
		rc = auth_session_refresh(call);
	fyai_cmd_done(call, rc ? -1 : 0,
		      rc ? fy_invalid :
		      fy_mapping(call->gb, "login", true));
}

static void auth_child_cancel(struct fyai_cmd_call *call)
{
	struct auth_child *child = call->priv;

	if (child && child->session)
		fyai_tools_user_program_close(child->session);
}

static void auth_child_cleanup(struct fyai_cmd_call *call)
{
	struct auth_child *child = call->priv;

	if (!child)
		return;
	if (child->session)
		fyai_tools_user_program_forget(child->session);
	free(child);
	call->priv = NULL;
}

static int auth_login_child(struct fyai_cmd_call *call)
{
	struct fyai_buf line = {0};
	struct auth_child *child;
	const char *account = fyai_cmd_arg_str(call, "account");
	char exe[4096];
	ssize_t n;
	int rc;

	n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	fyai_error_check(fyai_cmd_call_ctx(call), n > 0, err, "login: cannot find this program: %s",
			 strerror(errno));
	exe[n] = '\0';
	child = calloc(1, sizeof(*child));
	fyai_error_check(fyai_cmd_call_ctx(call), child, err, "login: out of memory");
	child->call = call;
	rc = fyai_shell_quote(&line, exe) ||
	     fyai_buf_append(&line, " auth openai login");
	if (!rc && fyai_cmd_arg_bool(call, "no_browser"))
		rc = fyai_buf_append(&line, " --no-browser");
	if (!rc && fyai_cmd_arg_bool(call, "manual"))
		rc = fyai_buf_append(&line, " --manual");
	if (!rc && fyai_cmd_arg_bool(call, "device_code"))
		rc = fyai_buf_append(&line, " --device-code");
	if (!rc && fyai_cmd_arg_bool(call, "new_account"))
		rc = fyai_buf_append(&line, " --new-account");
	if (!rc && account && *account)
		rc = fyai_buf_append(&line, " --account ") ||
		     fyai_shell_quote(&line, account);
	fyai_error_check(fyai_cmd_call_ctx(call), !rc, err_child, "login: out of memory");
	call->priv = child;
	call->cleanup = auth_child_cleanup;
	child->session = fyai_tools_config_program(fyai_cmd_call_ctx(call), line.data, "auth",
						   fy_seq_empty,
						   auth_child_exited, child);
	free(line.data);
	if (!child->session) {
		call->priv = NULL;
		free(child);
		return -1;	/* fyai_tools_config_program() says why */
	}
	call->cancel = auth_child_cancel;
	return FYAI_CMD_PENDING;
err_child:
	free(line.data);
	free(child);
err:
	return -1;
}

int fyai_cmd_auth_login(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_auth_login_request *request;

	if (auth_provider(call))
		return -1;
	if (fyai_cmd_call_ctx(call)->transport->client && call->surface == FYAI_CMD_SESSION)
		return auth_login_child(call);
	if (fyai_cmd_arg_bool(call, "manual") && call->surface == FYAI_CMD_CLI) {
		*result = fy_invalid;
		return fyai_auth_login(fyai_cmd_call_ctx(call), false, false, true,
			fyai_cmd_arg_str(call, "account"), fyai_cmd_arg_bool(call, "new_account"));
	}
	request = fyai_auth_login_submit((fyai_cmd_call_ctx(call))->cred,
					 fyai_cmd_arg_bool(call, "device_code"),
					 fyai_cmd_arg_bool(call, "no_browser") ||
					 fyai_cmd_arg_bool(call, "manual"),
					 fyai_cmd_arg_str(call, "account"),
					 fyai_cmd_arg_bool(call, "new_account"),
					 auth_login_complete, call);
	fyai_error_check(fyai_cmd_call_ctx(call), request, err,
			 "could not start authentication login");
	call->priv = request;
	call->cleanup = auth_login_cleanup;
	if (fyai_cmd_arg_bool(call, "manual")) {
		call->input = auth_login_input;
		fyai_result(fyai_cmd_call_ctx(call), "Paste the complete redirect URL into the input area. ^C or Escape cancels.\n");
	}
	/* A flow that failed at once has completed already. */
	if (call->done) {
		*result = call->result;
		return call->rc;
	}
	call->cancel = auth_login_cancel;
	return FYAI_CMD_PENDING;
err:
	return -1;
}

int fyai_cmd_auth_accounts(struct fyai_cmd_call *call, fy_generic *result)
{
	if (auth_provider(call))
		return -1;
	if (fyai_cmd_call_ctx(call)->transport->client)
		return auth_forward(call, "accounts", result);
	*result = fyai_auth_accounts_data(fyai_cmd_call_ctx(call), call->gb);
	return fy_is_valid(*result) ? 0 : -1;
}
