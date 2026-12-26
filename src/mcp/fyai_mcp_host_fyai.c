/*
 * fyai_mcp_host_fyai.c - what fyai gives the MCP client
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_mcp_oauth.h"
#include "fyai.h"
#include "fyai_ask.h"
#include "fyai_ui.h"
#include "fyai_tools.h"
#include "fyai_shell_capture.h"
#include "fyai_sink.h"
#include "fyai_agent.h"
#include "fyai_app.h"
#include "fyai_auth_util.h"
#include "fyai_display.h"
#include "fyai_host.h"
#include "fyai_mcp_host_ops.h"
#include "fyai_oauth.h"
#include "fyai_secret.h"
#include "utils.h"
#include "fyai_log.h"
#include "fyai_media.h"
#include "fyai_mcp_skills.h"
#include "fyai_scope.h"
#include "fyai_uimodel.h"
#include "fyai_base64.h"

#define MCP_SECRET_FILE_MAX	(64 * 1024)

static char *host_record_load(void *data, const char *name)
{
	return fyai_auth_store_read(data, name);
}

static int host_record_save(void *data, const char *name, const char *json)
{
	int lockfd, rc;

	lockfd = fyai_auth_store_lock(data, true);
	if (lockfd == -2)
		return -2;
	if (lockfd < 0)
		return -1;
	rc = fyai_auth_store_write(data, name, json);
	fyai_auth_store_unlock(lockfd);
	return rc;
}

static char *host_secret_file(const char *path)
{
	char *text;
	size_t len;
	FILE *f;

	f = fopen(path, "re");
	if (!f)
		return NULL;
	text = malloc(MCP_SECRET_FILE_MAX + 1);
	len = text ? fread(text, 1, MCP_SECRET_FILE_MAX, f) : 0;
	if (!text || ferror(f) || !feof(f) || !len) {
		free(text);
		text = NULL;
	} else {
		while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
			len--;
		text[len] = '\0';
	}
	fclose(f);
	return text;
}

static char *host_secret(void *data, fy_generic ref)
{
	struct fyai_ctx *ctx = data;
	struct fyai_diag *diag = fyai_ctx_diag(ctx);
	const char *type;
	const char *name;
	const char *value;
	char *stored;
	char *secret;
	size_t secret_len;
	int rc;

	fyai_diag_check(diag, fy_is_mapping(ref), err_out,
			 "MCP OAuth client secret must be an indirection");
	type = fy_get(ref, "type", "");
	name = fy_get(ref, "value", "");
	fyai_diag_check(diag, *name, err_out,
			 "MCP OAuth client secret has no name");
	if (!strcmp(type, "file")) {
		secret = host_secret_file(name);
		fyai_diag_check(diag, secret, err_out,
				 "could not read the MCP OAuth secret file "
				 "'%s'", name);
		return secret;
	}
	if (!strcmp(type, "env")) {
		value = getenv(name);
		fyai_diag_check(diag, value && *value, err_out,
				 "MCP OAuth client secret environment "
				 "variable '%s' is unset", name);
		return strdup(value);
	}
	fyai_diag_check(diag, !strcmp(type, "secret"), err_out,
			 "MCP OAuth client secret has unsupported type '%s'",
			 type);
	stored = strdup(fy_sprintfa("fyai:%s", name));
	fyai_diag_check(diag, stored, err_out,
			 "could not build MCP OAuth secret name");
	secret = NULL;
	secret_len = 0;
	rc = fyai_secret_kernel_get(stored, &secret, &secret_len);
	free(stored);
	fyai_diag_check(diag, rc == FYAI_SECRET_OK && secret && *secret,
			 err_out,
			 "MCP OAuth client secret '%s' is unavailable", name);
	return secret;

err_out:
	return NULL;
}

static void host_open_url(void *data, const char *server, const char *url)
{
	const char *lead;

	lead = fy_sprintfa("Authorize MCP server '%s':", server);
	fyai_print_login_url(data, lead ? lead : "Authorize the MCP server:",
			     "open the authorization page", url);
	fyai_oauth_open_browser(fyai_host_open_url_program(), url);
}

static struct fyai_mcp_oauth_refresh *
host_refresh_submit(void *data, const struct fyai_mcp_oauth_spec *spec,
		    fyai_mcp_oauth_done_fn done, void *userdata)
{
	return fyai_mcp_oauth_refresh_submit(data, spec, done, userdata);
}

static bool host_may_ask(void *data)
{
	return !fyai_agent_delegated(data);
}

static bool host_batch(void *data)
{
	struct fyai_ctx *ctx = data;

	return ctx->turn->answer_next < ctx->cfg->answer_count;
}

static bool host_can_elicit(void *data)
{
	return host_may_ask(data) &&
	       (fyai_ui_ask_available(data) || host_batch(data));
}

static int host_batch_answer(void *data, const char *notice, fy_generic question,
			     struct fyai_ask_reply *reply)
{
	struct fyai_ctx *ctx = data;
	const char *a;

	a = ctx->cfg->answers[ctx->turn->answer_next++];
	fyai_report(ctx, "%s\n> %s\n", notice, a ? a : "");
	return fyai_ask_reply_from_line(question, a ? a : "", reply);
}

static int host_ask(void *data, fy_generic questions, const char *from,
		    fyai_ask_done_fn done, void *user)
{
	return fyai_ask_open(data, questions, from, done, user);
}

static void host_ask_close(void *data, void *user)
{
	fyai_ask_close(data, user);
}

static void host_open_browser(void *data, const char *url)
{
	(void)data;
	fyai_oauth_open_browser(fyai_host_open_url_program(), url);
}

static int host_child_prepare(void *data, int in_fd, int out_fd, const char *cwd,
			      bool confine)
{
	struct fyai_child_spec spec = {
		.in_fd = in_fd,
		.out_fd = out_fd,
		.err_fd = -1,
		.ctty_fd = -1,
		.own_session = true,
		.workdir = cwd,
	};
	int rc;

	rc = fyai_child_exec_prepare(data, &spec);
	if (rc)
		return rc;
	if (confine && fyai_tools_confine(data))
		return 126;
	return 0;
}

/*
 * An image item as parts for the model: its words and the image, which a
 * grammar carries in the way it has. fy_invalid when the model reads no
 * images, or the item is not a supported image or is too large: the note of
 * mcp_item_text() stands then.
 */
static fy_generic host_image(void *data_ctx, struct fy_generic_builder *gb,
			     fy_generic item)
{
	struct fyai_ctx *ctx = data_ctx;
	struct fyai_media_image image = { 0 };
	fy_generic part, parts = fy_invalid;
	unsigned char *bytes = NULL;
	char label[32], *text = NULL;
	size_t len = 0;
	const char *data = fy_get(item, "data", "");
	int rc;

	if (strcmp(fy_get(item, "type", ""), "image") ||
	    !ctx->cfg->image_input_supported || !*data)
		goto out;
	bytes = fyai_base64_decode(data, &len);
	if (!bytes)
		goto out;
	if (ctx->cfg->media_max_bytes > 0 &&
	    len > (size_t)ctx->cfg->media_max_bytes)
		goto out;
	rc = fyai_media_image_bytes(NULL, gb, bytes, len,
				    fy_get(item, "mimeType", (const char *)NULL),
				    "mcp", &image);
	if (rc)
		goto out;
	part = fyai_media_image_part(gb, &image);
	if (!fy_is_valid(part))
		goto out;
	fyai_size_label(label, sizeof(label), (long long)image.bytes);
	rc = asprintf(&text, "image: %s %ux%u, %s (%llu bytes)",
		      fyai_media_type_name(image.type), image.width,
		      image.height, label, (unsigned long long)image.bytes);
	if (rc < 0) {
		text = NULL;
		goto out;
	}
	parts = fy_sequence(gb, fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
					   "text", text), part);
out:
	fyai_media_image_release(&image);
	free(text);
	free(bytes);
	return parts;
}

static void host_options(void *data, struct fyai_mcp_options *o)
{
	struct fyai_ctx *ctx = data;
	struct fyai_cfg *cfg = ctx->cfg;

	*o = (struct fyai_mcp_options) {
		.gb = cfg->gb,
		.arena = ctx->arena ? ctx->arena->gb : NULL,
		.pump = ctx->link ? ctx->link->pump : NULL,
		.user_agent = ctx->link ? ctx->link->user_agent : NULL,
		.servers = cfg->mcp_servers,
		.controller = cfg->mcp_controller,
		.auth_token = cfg->mcp_auth_token,
		.endpoint = cfg->mcp_endpoint,
		.protocol = cfg->mcp_protocol,
		.protocol_version = cfg->mcp_protocol_version,
		.sources = fy_get(cfg->config_doc, "sources", fy_invalid),
		.sources_attach = fy_get(cfg->config_doc, "sources_attach",
					 fy_invalid),
		.timeout = cfg->mcp_timeout,
		.probe_timeout = cfg->mcp_probe_timeout,
		.mrtr_rounds = cfg->mcp_mrtr_rounds,
		.enabled = cfg->mcp_enabled,
		.logging = cfg->mcp_logging,
	};
}

static struct jsonrpc_cfg host_rpc_cfg(void *data)
{
	return fyai_jsonrpc_cfg(data);
}

static void host_log(void *data, fy_generic record)
{
	(void)fyai_log_generic(data, "mcp", record);
}

static void host_tools_published(void *data)
{
	struct fyai_ctx *ctx = data;

	ctx->toolspec->spec = fy_invalid;
}

static int host_tools_apply(void *data)
{
	return fyai_request_state_apply(data);
}

static int host_record_delete(void *data, const char *name)
{
	int lockfd, rc;

	lockfd = fyai_auth_store_lock(data, true);
	if (lockfd < 0)
		return -2;
	rc = fyai_auth_store_delete(data, name);
	fyai_auth_store_unlock(lockfd);
	return rc ? -1 : 0;
}

static struct fy_generic_builder *host_rows_begin(void *data)
{
	return fyai_uimodel_begin(data);
}

static void host_rows_show(void *data, fy_generic rows)
{
	if (!fy_is_valid(rows) ||
	    fyai_uimodel_set_member(data, FYAI_UI_PANELS, "mcp", rows) < 0)
		fyai_warning(data, "mcp: cannot keep the servers for the display");
	fyai_uimodel_end(data);
}

static void host_hold(void *data, bool hold)
{
	struct fyai_ctx *ctx = data;
	struct fyai_scope_pin pin = { .held = !hold };

	if (hold)
		fyai_scope_pin(ctx->scope, &pin);
	else
		fyai_scope_unpin(ctx->scope, &pin);
}

static fy_generic host_skills_collect(void *data, struct fy_generic_builder *gb,
				      const char *server, fy_generic list,
				      fy_generic skills)
{
	return fyai_mcp_skills_collect(data, gb, server, list, skills);
}

static const char *host_env(void *data, const char *name)
{
	(void)data;
	return getenv(name);
}

static ssize_t host_executable(void *data, char *buf, size_t size)
{
	(void)data;
	return fyai_host_executable(buf, size);
}

const struct fyai_mcp_host fyai_mcp_host_fyai = {
	.env = host_env,
	.executable = host_executable,
	.options = host_options,
	.rpc_cfg = host_rpc_cfg,
	.log = host_log,
	.tools_published = host_tools_published,
	.tools_apply = host_tools_apply,
	.record_delete = host_record_delete,
	.rows_begin = host_rows_begin,
	.rows_show = host_rows_show,
	.hold = host_hold,
	.image = host_image,
	.skills_collect = host_skills_collect,
	.record_load = host_record_load,
	.record_save = host_record_save,
	.secret = host_secret,
	.open_url = host_open_url,
	.refresh_submit = host_refresh_submit,
	.refresh_cancel = fyai_mcp_oauth_refresh_cancel,
	.refresh_destroy = fyai_mcp_oauth_refresh_destroy,
	.refresh_abort = fyai_mcp_oauth_refresh_abort,
	.can_elicit = host_can_elicit,
	.may_ask = host_may_ask,
	.batch = host_batch,
	.batch_answer = host_batch_answer,
	.replies_free = fyai_ask_replies_free,
	.ask = host_ask,
	.ask_close = host_ask_close,
	.open_browser = host_open_browser,
	.child_prepare = host_child_prepare,
	.feed = &fyai_mcp_feed_fyai,
};
