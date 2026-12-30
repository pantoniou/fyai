/*
 * fyai_tools.c - tool decoding and execution
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef __FILC__
#include <stdfil.h>
#endif
#include <errno.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <unistd.h>

#include <fcntl.h>
#include <termios.h>
#include "fyai_reqcache.h"
#include "fyai_host.h"
#include <sys/ioctl.h>
#include <sys/wait.h>

#include "fyai_transport_boot.h"
#include "fyai_transport_sock.h"
#include "fyai_agent.h"
#include "fyai_monitor.h"
#include "fyai_tool_meter.h"
#include "fyai_tool_registry.h"
#include "fyai_branch.h"
#include "fyai_browser.h"
#include "fyai_agents.h"
#include "fyai_chrome.h"
#include "fyai_jsonrpc.h"
#include "fyai_config.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_markdown.h"
#include "fyai_patch.h"
#include "fyai_sandbox.h"
#include "fyai_sandbox_profile.h"
#include "fyai_session.h"
#include "fyai_storage.h"
#include "fyai_terminal.h"
#include "fyai_terminal_session.h"
#include "fyai_output.h"
#include "fyai_ask.h"
#include "fyai_skill.h"
#include "fyai_mcp_skills.h"
#include "fyai_settings.h"
#include "fyai_cred.h"
#include "fyai_todo.h"
#include "fyai_pstatus.h"
#include "fyai_home.h"
#include "fyai_tools.h"
#include "fyai_tools_int.h"
#include "fyai_orphan.h"
#include "fyai_view.h"
#include "fyai_cover.h"
#include "fyai_fsview.h"
#include "fyai_media.h"
#include "fyai_auth_util.h"
#include "fyai_asks.h"
#include "fyai_fleet_watch.h"
#include "fyai_wait.h"
#include "fyai_prof.h"
#include "fyai_render.h"
#include "fyai_sink.h"
#include "fyai_ui.h"
#include "fyai_uimodel.h"
#include "fyai_uilog.h"
#include "fyai_uiwork.h"
#include "fyai_uitranscript.h"
#include "fyai_workpane.h"
#include "fyai_shell_capture.h"

const char *fyai_tool_name_canonical(const char *name)
{
	return name && !strcmp(name, FYAI_TOOL_EXEC_WIRE_NAME) ? "shell" : name;
}

const char *fyai_tool_call_name(struct fyai_ctx *ctx, fy_generic tool_call)
{
	fy_generic v;

	if (fy_equal(fy_get(tool_call, "type"), "shell_call"))
		return "shell";

	v = fy_get(tool_call, "name");
	return fyai_tool_name_canonical(
		fy_gb_intern_string(ctx->transient->gb, fy_cast(v, "")));
}

/*
 * The shell tool takes its command as "command". Codex calls it "cmd", and
 * models that learned that name send it. Treat it as the same argument.
 */
static fy_generic fyai_tool_args_normalize(struct fy_generic_builder *gb,
					   const char *name, fy_generic args)
{
	fy_generic cmd;

	if (!name || strcmp(fyai_tool_name_canonical(name), "shell") ||
	    !fy_is_mapping(args) || fy_is_valid(fy_get(args, "command",
						       fy_invalid)))
		return args;
	cmd = fy_get(args, "cmd", fy_invalid);
	if (!fy_is_string(cmd))
		return args;
	args = fy_assoc(gb, args, "command", cmd);
	return fy_disassoc(gb, args, "cmd");
}

/* True when a call of the shell tool names no command to run. */
bool fyai_shell_args_lack_command(const char *name, fy_generic args)
{
	return name && !strcmp(fyai_tool_name_canonical(name), "shell") &&
	       fy_is_mapping(args) &&
	       !fy_is_string(fy_get(args, "command", fy_invalid));
}

fy_generic fyai_tool_call_args(struct fyai_ctx *ctx, fy_generic tool_call)
{
	const char *args_text;

	args_text = fy_get(tool_call, "arguments", "");
	return fyai_tool_args_normalize(fyai_ctx_transient_gb(ctx),
		fyai_tool_call_name(ctx, tool_call),
		fyut_parse_json_string(fyai_ctx_transient_gb(ctx), args_text));
}

const char *fyai_tool_call_id(struct fyai_ctx *ctx, fy_generic tool_call)
{
	fy_generic id;

	id = fy_get(tool_call, "call_id", fy_invalid);
	return fy_gb_intern_string(fyai_ctx_transient_gb(ctx),
				   fy_castp(&id, ""));
}

fy_generic fyai_tool_call_set_args(struct fyai_ctx *ctx, fy_generic tool_call,
				   fy_generic args)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *json;

	/* A native shell call has no arguments of a function to replace. */
	if (fy_equal(fy_get(tool_call, "type"), "shell_call"))
		return tool_call;
	json = fyut_emit_json_string(gb, args);
	if (!json)
		return fy_invalid;
	return fy_assoc(gb, tool_call, "arguments", fy_value(gb, json));
}

/*
 * The call that @tool_call runs as: the call itself, or the call that the
 * expand function of its tool makes of it, with the same id. The scheduler
 * decides on this call and the job runs it; the turn keeps @tool_call, so
 * the result answers the call that the model made.
 */
fy_generic fyai_tool_call_effective(struct fyai_ctx *ctx,
				    fy_generic tool_call)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const struct fyai_tool_def *def;
	const char *name, *call_id, *json;
	fy_generic args, id;

	if (fy_equal(fy_get(tool_call, "type"), "shell_call"))
		return tool_call;
	def = fyai_tool_find(fyai_tool_call_name(ctx, tool_call));
	if (!def || !def->expand)
		return tool_call;
	args = fyai_tool_call_args(ctx, tool_call);
	if (!fy_is_mapping(args))
		return tool_call;
	id = fy_get(tool_call, "call_id", fy_invalid);
	call_id = fy_castp(&id, "");
	if (!def->expand(ctx, args, call_id, &name, &args))
		return tool_call;
	json = fyut_emit_json_string(gb, args);
	if (!json)
		return tool_call;
	return fy_assoc(gb, tool_call, "name", fy_value(gb, name),
			"arguments", fy_value(gb, json));
}

/* True when a shell call names a shell that must stay open. */
bool fyai_shell_named_call(struct fyai_ctx *ctx, fy_generic tool_call)
{
	fy_generic args;
	const char *name;

	if (!fy_equal(fyai_tool_call_name(ctx, tool_call), "shell"))
		return false;
	args = fyai_tool_call_args(ctx, tool_call);
	if (!fy_is_mapping(args))
		return false;
	/* The name of a command in the background names a monitor, not a session. */
	if (fy_get(args, "background", false))
		return false;
	name = fy_get(args, "name", "");
	return !fy_str_empty(name);
}

/* A named shell is a session only when it requested a terminal. */
bool fyai_shell_session_call(struct fyai_ctx *ctx, fy_generic tool_call)
{
	if (!fyai_shell_named_call(ctx, tool_call))
		return false;
	return fyai_shell_tty_requested(ctx,
					fyai_tool_call_args(ctx, tool_call));
}

bool fyai_shell_session_display(struct fyai_ctx *ctx, fy_generic tool_call)
{
	const char *name;

	if (!ctx)
		return false;
	name = fyai_tool_call_name(ctx, tool_call);
	if (fyai_tool_has(name, FYAI_TOOL_SILENT))
		return true;
	return fyai_shell_session_call(ctx, tool_call);
}

/* Format the invocation Markdown through the same emitter used by history. */
char *fyai_format_tool_header(struct fyai_ctx *ctx, const char *tool,
			      fy_generic args, int preview_lines)
{
	char *md = NULL;
	size_t mdlen = 0;
	FILE *mf;

	mf = open_memstream(&md, &mdlen);
	if (!mf)
		return NULL;
	fyai_emit_tool_call(ctx, mf, ctx->transient->gb, tool, args, preview_lines,
			    NULL);
	fclose(mf);
	return md;
}

/* Build the shared live and stored shell view. */
int fyai_shell_view(struct fyai_ctx *ctx, const char *command,
		    fy_generic args, char **title,
		    struct fyai_buf *body)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic desc, workdir, timeout;
	fy_generic disp;

	desc = fy_get(args, "description", fy_null);
	workdir = fy_get(args, "workdir", fy_null);
	timeout = fy_get(args, "timeout", fy_null);
	disp = fy_null_filtered_mapping(
		gb,
		"command", command,
		"description", desc,
		"workdir", workdir,
		"timeout", timeout);
	return fyai_tool_call_view(ctx, "shell", disp, 0, title, body);
}

/* Print a tool title row and its rendered body to @fp. */
/* The tool title and its already-rendered body, on the status stream. */
void fyai_print_tool_view(struct fyai_ctx *ctx, const char *title,
			  struct fyai_buf *body)
{
	if (title && *title)
		(void)fyai_sink_markdown(ctx->out->sink, FYAI_SINK_STATUS, title);
	if (body->len)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
				      body->data, body->len);
}

char *fyai_format_shell_label(fy_generic args)
{
	fy_generic desc, name, title;
	const char *description, *session;
	char *label;

	desc = fy_get(args, "description");
	name = fy_get(args, "name");
	description = fy_castp(&desc, "");
	session = fy_castp(&name, "");
	/* Use explicit title instead of shell label for nested fyai. */
	title = fy_get(args, "_fyai_title");
	if (fy_is_string(title)) {
		if (asprintf(&label, "**%s**\n", fy_castp(&title, "")) < 0)
			return NULL;
		return label;
	}
	if (*session) {
		if (asprintf(&label, "**shell** [%s]%s%s\n", session,
			     *description ? " " : "", description) < 0)
			return NULL;
	} else if (asprintf(&label, "**shell**%s%s%s\n",
			    *description ? " [" : "", description,
			    *description ? "]" : "") < 0) {
		return NULL;
	}
	return label;
}

char *fyai_tool_call_label(struct fyai_ctx *ctx, const char *name,
			   fy_generic args)
{
	const struct fyai_tool_def *def;
	struct fyai_buf body = {0};
	char *title = NULL;
	size_t len;

	name = fyai_tool_name_canonical(name);
	args = fyai_tool_args_normalize(ctx->transient->gb, name, args);
	if (!fy_is_mapping(args) || fy_empty(args)) {
		if (asprintf(&title, "**%s**", name) < 0)
			return NULL;
		return title;
	}
	def = fyai_tool_find(name);
	if (def && def->label)
		title = def->label(args);
	else if (fyai_tool_call_view(ctx, name, args, 0, &title, &body))
		title = NULL;
	free(body.data);
	if (!title)
		return NULL;
	len = strlen(title);
	while (len && (title[len - 1] == '\n' || title[len - 1] == '\r'))
		title[--len] = '\0';
	return title;
}

/*
 * Return a short failure cause for the label beside the failure mark.
 *
 * Keep the complete failure information in the tool result for the model. The
 * label contains only a short cause. Return NULL for a successful call or when
 * no specific cause is available. The caller owns the returned string.
 */
char *fyai_tool_error_cause(fy_generic result)
{
	fy_generic outcome, entry;
	const char *p, *nl, *last;
	long long n;
	char *s;
	int rc;

	last = NULL;
	/*
	 * A native shell result is a sequence of {stdout, stderr, outcome}.
	 * Report the first entry that did not complete successfully.
	 */
	if (fy_is_sequence(result)) {
		fy_foreach(entry, result) {
			outcome = fy_get(entry, "outcome");
			if (fy_equal(fy_get(outcome, "type"), "timeout")) {
				n = fy_get(outcome, "timeout_ms", 0LL);
				rc = asprintf(&s, "timed out after %lld ms", n);
				return rc < 0 ? NULL : s;
			}
			if (fy_equal(fy_get(outcome, "type"), "signal")) {
				n = fy_get(outcome, "signal", 0LL);
				rc = asprintf(&s, "killed by signal %lld", n);
				return rc < 0 ? NULL : s;
			}
			n = fy_get(outcome, "exit_code", 0LL);
			if (n) {
				rc = asprintf(&s, "exit %lld", n);
				return rc < 0 ? NULL : s;
			}
		}
		return NULL;
	}
	if (!fy_is_string(result))
		return NULL;
	/*
	 * All other tools report a failure as text. A "tool error: " line
	 * can occur at the end of the captured output.
	 */
	p = fy_castp(&result, "");
	for (nl = strstr(p, "tool error: "); nl; nl = strstr(nl + 1, "tool error: "))
		last = nl;
	if (!last)
		return NULL;
	p = last + strlen("tool error: ");
	nl = strchr(p, '\n');
	return nl ? strndup(p, (size_t)(nl - p)) : strdup(p);
}

/* Resolved display data for one patch call. */
struct fyai_patch_display {
	char *id;
	char *unified;
	struct fyai_patch_display *next;
};

/* Return the provider tool-call ID. */
static fy_generic patch_call_id(fy_generic tool_call)
{
	fy_generic id;

	id = fy_get(tool_call, "call_id");
	return fy_is_string(id) ? id : fy_get(tool_call, "id");
}

void fyai_patch_display_record(struct fyai_ctx *ctx, fy_generic tool_call,
			       const char *unified)
{
	struct fyai_patch_display *entry = NULL;
	fy_generic gid;
	const char *id;

	if (fy_str_empty(unified))
		return;
	entry = calloc(1, sizeof(*entry));
	fyai_error_check(ctx, entry, out, "could not allocate patch display data");
	gid = patch_call_id(tool_call);
	id = fy_castp(&gid, (const char *)NULL);
	entry->id = id ? strdup(id) : NULL;
	fyai_error_check(ctx, !id || entry->id, out,
			 "could not copy the patch call ID");
	entry->unified = strdup(unified);
	fyai_error_check(ctx, entry->unified, out,
			 "could not copy patch display data");
	entry->next = ctx->jobs->patch_views;
	ctx->jobs->patch_views = entry;
	return;
out:
	if (entry) {
		free(entry->id);
		free(entry->unified);
		free(entry);
	}
}

const char *fyai_patch_display_text(struct fyai_ctx *ctx, fy_generic tool_call)
{
	struct fyai_patch_display *entry;
	fy_generic gid;
	const char *id;

	gid = patch_call_id(tool_call);
	id = fy_castp(&gid, (const char *)NULL);
	for (entry = ctx->jobs->patch_views; entry; entry = entry->next) {
		if (!entry->id || !id) {
			if (!entry->id && !id)
				return entry->unified;
			continue;
		}
		if (!strcmp(entry->id, id))
			return entry->unified;
	}
	return NULL;
}

void fyai_patch_display_clear(struct fyai_ctx *ctx)
{
	struct fyai_patch_display *entry;
	struct fyai_patch_display *next;

	for (entry = ctx->jobs->patch_views; entry; entry = next) {
		next = entry->next;
		free(entry->id);
		free(entry->unified);
		free(entry);
	}
	ctx->jobs->patch_views = NULL;
}

/* Build an apply_patch work band. */
static int patch_band_view(struct fyai_ctx *ctx, fy_generic tool_call,
			   char **title, struct fyai_buf *body,
			   fy_generic *sourcep)
{
	const char *resolved;
	fy_generic args;

	args = fyai_tool_call_args(ctx, tool_call);
	resolved = fyai_patch_display_text(ctx, tool_call);
	if (resolved)
		args = fy_mapping("patch", resolved);
	return fyai_tool_call_view_source(ctx, "apply_patch", args,
			fyai_tool_preview_lines(ctx->cfg, "apply_patch"),
			title, body, ctx->transient->gb, sourcep);
}

void fyai_patch_band_refresh(struct fyai_ctx *ctx, fy_generic tool_call)
{
	struct fyai_buf body = {0};
	fy_generic source;
	char *title = NULL;

	if (!fyai_sink_bands_available(ctx->out->sink) || !ctx->cfg->markdown)
		return;
	if (!fyai_patch_display_text(ctx, tool_call))
		return;
	if (!patch_band_view(ctx, tool_call, &title, &body, &source) &&
	    body.len) {
		fyai_sink_band_paint(fyai_sink_band_shared(ctx->out->sink), NULL,
				     NULL, body.data, body.len, NULL);
		fyai_uiwork_band_view(ctx, fyai_sink_band_shared(ctx->out->sink),
				      source);
	}
	free(body.data);
	free(title);
}

void fyai_print_tool_call(struct fyai_ctx *ctx, fy_generic tool_call,
			  bool execute)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const char *name;
	const char *command;
	struct fyai_buf body = {0};
	char *header;
	fy_generic args, source;
	fy_generic cmdv;

	/* A delegated agent prints tool calls only into a model that is read. */
	if (fyai_agent_delegated(ctx) && !fyai_uimodel_consumed(ctx))
		return;
	args = fy_invalid;
	name = fyai_tool_call_name(ctx, tool_call);
	if (fy_equal(fy_get(tool_call, "type"), "shell_call")) {
		cmdv = fy_get_at_path(tool_call, "action", "commands", 0);
		command = fy_castp(&cmdv, "");
	} else if (fy_equal(name, "shell")) {
		args = fyai_tool_call_args(ctx, tool_call);
		command = fy_get(args, "command", "");
	} else {
		command = "";
	}

	if (cfg->markdown && fy_equal(name, "agent")) {
		args = fyai_tool_call_args(ctx, tool_call);
		command = fy_get(args, "description", "");
		header = fyai_format_tool_header(ctx, "agent",
			fy_mapping("name", fy_get(args, "name", ""),
				   "description", *command ? command : name), 0);
		if (fyai_sink_bands_available(ctx->out->sink)) {
			fyai_sink_band_open(ctx->out->sink, true,
					    header ? header : "agent", NULL);
		} else if (header) {
			(void)fyai_sink_markdown(ctx->out->sink, FYAI_SINK_STATUS,
						 header);
		} else {
			fyai_report(ctx, "  agent %s\n",
				*command ? command : name);
		}
		free(header);
		ctx->jobs->output_displayed = true;
		return;
	}
	if (cfg->markdown && fy_equal(name, "shell")) {
		/*
		 * Live shell output streams progressively into a bounded,
		 * indented, in-place region - the same libfymd4c fenced render
		 * (row limit + indent) as the history view, only updated live as
		 * the command's output arrives, so live and history match.
		 */
		if (fyai_sink_bands_available(ctx->out->sink)) {
			header = fyai_format_shell_label(args);
			fyai_sink_band_open(ctx->out->sink, true,
					    header ? header : "shell",
					    *command ? command : name);
		} else if (!fyai_shell_view(ctx, *command ? command : name,
					    args, &header, &body)) {
			fyai_print_tool_view(ctx, header, &body);
		} else {
			fyai_report(ctx, "  shell %s\n",
				*command ? command : name);
		}
		free(header);
		free(body.data);
		memset(&body, 0, sizeof(body));
		/* Allocate a stream only for an executing call. */
		ctx->jobs->stream = execute ?
			calloc(1, sizeof(*ctx->jobs->stream)) : NULL;
		if (ctx->jobs->stream != NULL &&
		    fyai_fenced_stream_start(ctx->jobs->stream, ctx, cfg, NULL,
					     cfg->tool_preview_lines > 0 ?
					     (size_t) cfg->tool_preview_lines : 0,
					     markdown_tool_output_indent(cfg),
					     stderr,
					     fyai_sink_bands_available(ctx->out->sink) ||
					     terminal_is_tty(STDERR_FILENO)) != 0) {
			free(ctx->jobs->stream);
			ctx->jobs->stream = NULL;
		}
		ctx->jobs->output_displayed = true;
	} else if (cfg->markdown && fyai_sink_bands_available(ctx->out->sink) &&
		   fy_equal(name, "apply_patch")) {
		/* Show the patch in a marked work band. */
		if (patch_band_view(ctx, tool_call, &header, &body, &source))
			header = NULL;
		fyai_sink_band_open(ctx->out->sink, true,
				    header ? header : "**patch**", NULL);
		if (body.len) {
			fyai_sink_band_paint(fyai_sink_band_shared(ctx->out->sink),
					     NULL, NULL, body.data, body.len,
					     NULL);
			fyai_uiwork_band_view(ctx,
				fyai_sink_band_shared(ctx->out->sink), source);
		}
		free(body.data);
		free(header);
		ctx->jobs->output_displayed = true;
	} else if (cfg->markdown && fyai_sink_bands_available(ctx->out->sink) &&
		   fy_any_equal(name, "read_file", "write_file")) {
		args = fyai_tool_call_args(ctx, tool_call);
		if (fyai_tool_call_view_source(ctx, name, args,
					fyai_tool_preview_lines(cfg, name),
					&header, &body, ctx->transient->gb,
					&source))
			header = NULL;
		fyai_sink_band_open(ctx->out->sink, true, header ? header : name,
				    NULL);
		if (body.len) {
			fyai_sink_band_paint(fyai_sink_band_shared(ctx->out->sink),
					     NULL, NULL, body.data, body.len,
					     NULL);
			fyai_uiwork_band_view(ctx,
				fyai_sink_band_shared(ctx->out->sink), source);
		}
		free(body.data);
		memset(&body, 0, sizeof(body));
		free(header);
		ctx->jobs->output_displayed = true;
	} else if (*command) {
		fyai_report(ctx, "fyai $ %s\n", command);
	} else {
		fyai_report(ctx, "fyai $ %s\n", name);
	}
	if (fy_equal(name, "shell"))
		ctx->jobs->output_displayed = true;
}

static void fyai_shell_live_close(struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->jobs->stream)
		return;
	fyai_fenced_stream_finish(ctx->jobs->stream);
	free(ctx->jobs->stream);
	ctx->jobs->stream = NULL;
}

/* Send tool progress to the parent through JSON-RPC. */
void fyai_tool_progress_emit(struct fyai_ctx *ctx, const char *data, size_t len)
{
	struct fy_generic_builder *gb;
	const char *text;
	char *copy;

	if (!ctx || !ctx->jobs->rpc || !len)
		return;
	/* The model of the agent has the output already. */
	if (fyai_agent_streamed(ctx))
		return;
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return;
	/* The chunk is not NUL-terminated and may hold partial output. */
	copy = malloc(len + 1);
	if (!copy)
		return;
	memcpy(copy, data, len);
	copy[len] = '\0';
	text = fy_gb_intern_string(gb, copy);
	free(copy);
	(void)fyrpc_notify(ctx->jobs->rpc, "tool/progress",
			   fy_gb_mapping(gb, "text", text));
}

void fyai_tool_progress_flush(struct fyai_ctx *ctx)
{
	struct fyai_event_loop *el;

	if (!ctx || !ctx->jobs->rpc)
		return;
	el = fyai_ctx_loop(ctx);
	if (!el)
		return;
	while (fyrpc_conn_has_output(ctx->jobs->rpc))
		if (fyai_event_loop_step(el, 1000) <= 0)
			break;
}

static void fyai_shell_output(void *userdata,
			      enum shell_output_stream stream,
			      const char *data, size_t len)
{
	struct fyai_ctx *ctx = userdata;

	if (!len)
		return;
	(void)stream;
	/* Forward output unless the model of this agent shows it. */
	fyai_tool_progress_emit(ctx, data, len);
	/* A delegated sub-agent that nobody reads has nowhere to render. */
	if (fyai_agent_delegated(ctx) && !fyai_uimodel_consumed(ctx))
		return;

	/*
	 * Don't feed binary chunks to the terminal or the fenced renderer; the
	 * post-capture site prints a "binary output: N bytes" summary with the
	 * true total length instead.
	 */
	if (fyut_data_is_binary(data, len))
		return;

	/* Markdown streams progressively into the bounded live region; plain
	 * mode dumps raw output for scripting visibility. */
	if (ctx && ctx->cfg->markdown) {
		if (ctx->jobs->stream)
			fyai_fenced_stream_push(ctx->jobs->stream, data, len);
		return;
	}

	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS, data, len);
	if (data[len - 1] != '\n')
		(void)fyai_report(ctx, "\n");
}

/*
 * Return the model-requested time limit in milliseconds, or 0 if it is absent.
 * The `shell` function tool uses `timeout` in its arguments. The native
 * Responses `shell_call` uses `timeout_ms` in its action. The caller limits
 * each untrusted value to `shell/max_timeout_ms`.
 */
static long long fyai_shell_timeout_requested(fy_generic call, bool native)
{
	if (native)
		return fy_get(fy_get(call, "action"), "timeout_ms", 0LL);
	return fy_get(call, "timeout", 0LL);
}

/* Return the bounded time limit for a shell call. */
unsigned int fyai_shell_timeout_ms(struct fyai_ctx *ctx, fy_generic call,
				   bool native)
{
	struct fyai_cfg *cfg = ctx->cfg;
	long long ms;

	if (ctx->cfg->tool_child || fy_get(call, "_fyai_user_owned", false))
		return 0;
	ms = fyai_shell_timeout_requested(call, native);
	if (ms <= 0)
		ms = cfg->shell_timeout_ms;
	/*
	 * A monitor does not hold the turn, and the monitor tool has bounded its limit
	 * already: the ceiling of a foreground call would cut it short, and the
	 * model was told the limit it asked for.
	 */
	if (cfg->shell_max_timeout_ms > 0 && ms > cfg->shell_max_timeout_ms &&
	    !fy_is_valid(fy_get(call, "_fyai_monitor", fy_invalid)))
		ms = cfg->shell_max_timeout_ms;
	return ms > 0 ? (unsigned int)ms : 0;
}

/* Use the configured limit unless the model supplies a bounded limit. */
static size_t fyai_read_max_bytes(struct fyai_ctx *ctx, fy_generic args)
{
	struct fyai_cfg *cfg = ctx->cfg;
	long long n;

	n = fy_get(args, "max_bytes", 0LL);
	if (n <= 0)
		n = cfg->read_max_bytes;
	else if (cfg->read_hard_max_bytes > 0 && n > cfg->read_hard_max_bytes)
		n = cfg->read_hard_max_bytes;
	return n > 0 ? (size_t)n : 0;
}

/*
 * Format shared between fyai_read_file_tool() and read_note_parse() for the
 * truncation note appended to partial reads, so the meter parses the exact
 * string emitted by the tool.
 */
#define READ_NOTE_PREFIX	"\n[fyai: lines "
#define READ_NOTE_WINDOW	"%lld-%lld of %lld shown"

/* Get the window of the last note in @result. Return 0, or -1 without one. */
static int read_note_parse(const char *result, long long *first,
			   long long *last, long long *total)
{
	const char *p, *n;
	int end = 0;

	for (p = NULL, n = strstr(result, READ_NOTE_PREFIX); n;
	     n = strstr(n + 1, READ_NOTE_PREFIX))
		p = n;
	if (!p)
		return -1;
	if (sscanf(p + sizeof(READ_NOTE_PREFIX) - 1, READ_NOTE_WINDOW "%n",
		   first, last, total, &end) != 3 || !end)
		return -1;
	return 0;
}

#define READ_RAW_DEFAULT_BYTES	4096
#define READ_RAW_MAX_BYTES	(READ_RAW_DEFAULT_BYTES * 16)

/*
 * The bytes of a window of any file as a hexdump or as base64, and the offset
 * that continues it. A base64 window is a multiple of three bytes until the
 * end of the file, so the windows join into the one text that write_file takes.
 */
static char *read_raw_window(const char *path, long long offset_bytes,
			     size_t max_bytes, bool base64)
{
	size_t len, full, start, next;
	char *data, *body, *out = NULL;
	const char *fmt = base64 ? "base64" : "hex";
	int rc;

	start = offset_bytes > 0 ? (size_t)offset_bytes : 0;
	if (!max_bytes || max_bytes > READ_RAW_MAX_BYTES)
		max_bytes = READ_RAW_DEFAULT_BYTES;
	if (base64)
		max_bytes -= max_bytes % 3 ? max_bytes % 3 : 0;
	data = fyut_read_file_bytes(path, start, max_bytes, &len, &full);
	if (!data)
		return NULL;
	body = base64 ? fyai_base64_encode((unsigned char *)data, len) :
			fyai_hexdump(data, len, start);
	free(data);
	if (!body)
		return NULL;
	next = start + len;
	if (!len)
		rc = asprintf(&out, "[fyai: no bytes returned - the file has "
			      "%zu bytes and the read started at byte %zu]\n",
			      full, start);
	else if (next < full)
		rc = asprintf(&out, "%s\n[fyai: bytes %zu-%zu of %zu; continue "
			      "with format=%s offset_bytes=%zu]\n",
			      body, start, next - 1, full, fmt, next);
	else
		rc = asprintf(&out, "%s\n[fyai: bytes %zu-%zu of %zu]\n", body,
			      start, next - 1, full);
	free(body);
	return rc < 0 ? NULL : out;
}

/* The report for a binary file: what it is, and how to read it further. */
static char *read_binary_report(const char *path, size_t full)
{
	enum fyai_media_type type = FYAI_MEDIA_TYPE_UNKNOWN;
	unsigned int w = 0, h = 0;
	char label[32], what[96] = "binary data";
	size_t len;
	char *head, *out;
	int rc;

	head = fyut_read_file_bytes(path, 0, FYAI_MEDIA_HEAD_MAX, &len, NULL);
	if (head && !fyai_media_sniff(head, len, &type)) {
		if (!fyai_media_dimensions(head, len, type, &w, &h))
			snprintf(what, sizeof(what), "%s image, %ux%u",
				 fyai_media_type_name(type), w, h);
		else
			snprintf(what, sizeof(what), "%s image",
				 fyai_media_type_name(type));
	}
	free(head);
	fyai_size_label(label, sizeof(label), (long long)full);
	rc = asprintf(&out, "binary file: %zu bytes, %s (%s); read its bytes "
		      "with format=hex or format=base64\n", full, what, label);
	return rc < 0 ? NULL : out;
}

/* Return a bounded file result and report truncation. */
static char *fyai_read_file_tool(struct fyai_ctx *ctx, fy_generic args)
{
	struct fyut_read_text_info info;
	long long offset, offset_bytes, limit;
	const char *path, *format;
	size_t max_bytes;
	char *text, *out;
	int rc;

	path = fy_get(args, "path", "");
	offset = fy_get(args, "offset", 0LL);
	offset_bytes = fy_get(args, "offset_bytes", -1LL);
	limit = fy_get(args, "limit", 0LL);
	max_bytes = fyai_read_max_bytes(ctx, args);

	format = fy_get(args, "format", "");
	if (!strcmp(format, "hex") || !strcmp(format, "base64"))
		return read_raw_window(path, offset_bytes, max_bytes,
				       format[0] == 'b');

	text = fyut_read_text_file_window(path, offset, offset_bytes, limit, max_bytes,
					  &info);
	if (!text)
		return NULL;

	/* A binary file returns a report of what it is. */
	if (info.binary) {
		free(text);
		return read_binary_report(path, info.full_bytes);
	}

	/* Report an offset past the end as an empty window. */
	if (!info.first_line) {
		free(text);
		rc = asprintf(&out,
			      "[fyai: no lines returned - the file has %lld "
			      "lines and the read started at line %lld]\n",
			      info.total_lines, offset < 1 ? 1 : offset);
		return rc < 0 ? NULL : out;
	}

	/* Return a complete final window without a continuation note. */
	if (!info.byte_capped && info.last_line >= info.total_lines)
		return text;

	/* Report the returned window and the next offset. */
	if (info.byte_capped)
		rc = asprintf(&out,
			      "%s" READ_NOTE_PREFIX READ_NOTE_WINDOW " "
			      "(byte limit reached); continue with "
			      "offset_bytes=%zu]\n",
			      text, info.first_line, info.last_line,
			      info.total_lines, info.next_byte);
	else
		rc = asprintf(&out,
			      "%s" READ_NOTE_PREFIX READ_NOTE_WINDOW "; "
			      "continue with offset=%lld]\n",
			      text, info.first_line, info.last_line,
			      info.total_lines, info.last_line + 1);
	free(text);
	return rc < 0 ? NULL : out;
}

/* Return the configured or model-supplied shell output budget in bytes. */
size_t fyai_shell_output_bytes(struct fyai_ctx *ctx, fy_generic call)
{
	struct fyai_cfg *cfg = ctx->cfg;
	long long n;

	n = fy_get(call, "max_output_tokens", 0LL);
	if (n <= 0)
		n = cfg->shell_max_output_tokens;
	else if (cfg->shell_hard_max_output_tokens > 0 &&
		 n > cfg->shell_hard_max_output_tokens)
		n = cfg->shell_hard_max_output_tokens;
	if (n <= 0)
		return 0;
	return (size_t)n * FYAI_BYTES_PER_TOKEN;
}

/*
 * The PTY size for one call: the model's request, then the configuration, then
 * the real terminal the parent recorded, then the fixed default. A size the
 * model asks for is bounded, because a huge screen costs output budget for no
 * gain.
 */
#define FYAI_TTY_MAX_ROWS	1000
#define FYAI_TTY_MAX_COLS	1000

static int fyai_shell_tty_dim(long long asked, int configured, int actual,
			      int dflt, int max)
{
	int n;

	n = asked > 0 ? (int)(asked < max ? asked : max) :
	    configured > 0 ? configured :
	    actual > 0 ? actual : dflt;
	return n > max ? max : n;
}

void fyai_shell_tty_size(struct fyai_ctx *ctx, fy_generic call,
			 int *rowsp, int *colsp)
{
	struct fyai_cfg *cfg = ctx->cfg;

	*rowsp = fyai_shell_tty_dim(fy_get(call, "rows", 0LL),
				    cfg->shell_tty_rows, ctx->tty->rows,
				    FYAI_TTY_ROWS_DEFAULT, FYAI_TTY_MAX_ROWS);
	*colsp = fyai_shell_tty_dim(fy_get(call, "cols", 0LL),
				    cfg->shell_tty_cols, ctx->tty->cols,
				    FYAI_TTY_COLS_DEFAULT, FYAI_TTY_MAX_COLS);
}

/* Read the call's tty choice, falling back to shell/tty. */
bool fyai_shell_tty_requested(struct fyai_ctx *ctx, fy_generic call)
{
	fy_generic tty;

	tty = fy_get(call, "tty", fy_invalid);
	if (fy_generic_is_bool(tty))
		return fy_castp(&tty, (_Bool)false);
	return ctx->cfg->shell_tty;
}

/*
 * The shell of a tool call that names none and for which shell/shell is empty:
 * bash where the system has it, so a command that the model writes meets one
 * dialect on every host, and else the empty string, which runs /bin/sh.
 */
static const char *fyai_shell_default(void)
{
	static const char *const bash[] = {
		"/bin/bash", "/usr/bin/bash", "/usr/local/bin/bash", NULL,
	};
	const char *const *p;

	for (p = bash; *p; p++)
		if (!access(*p, X_OK))
			return *p;
	return "";
}

/* Read the call's shell, falling back to shell/shell, then to the default. */
const char *fyai_shell_shell_requested(struct fyai_ctx *ctx,
				       fy_generic call)
{
	const char *shell;

	/*
	 * The typed accessor addresses the stored item, so the pointer is
	 * that of @call and not that of a copy. It lives as long as the call.
	 */
	shell = fy_get(call, "shell", "");
	if (!fy_str_empty(shell))
		return shell;
	return !fy_str_empty(ctx->cfg->shell_shell) ? ctx->cfg->shell_shell :
							fyai_shell_default();
}

bool fyai_shell_login_requested(struct fyai_ctx *ctx, fy_generic call)
{
	fy_generic login;

	login = fy_get(call, "login", fy_invalid);
	if (fy_generic_is_bool(login))
		return fy_castp(&login, (_Bool)false);
	return ctx->cfg->shell_login;
}

/* Keep the end of a stream and report the number of omitted bytes. */
char *fyai_shell_bound_alloc(const char *text, size_t max_bytes)
{
	const char *cut, *nl;
	size_t len, drop;
	char *out;
	int rc;

	if (!text)
		return NULL;
	len = strlen(text);
	if (!max_bytes || len <= max_bytes)
		return NULL;

	drop = len - max_bytes;
	cut = text + drop;
	nl = memchr(cut, '\n', len - drop);
	if (nl && (size_t)(nl + 1 - text) < len)
		cut = nl + 1;
	rc = asprintf(&out,
		"[fyai: %zu of %zu bytes elided; the end of the output follows]\n%s",
		(size_t)(cut - text), len, cut);
	return rc < 0 ? NULL : out;
}

/* Give standard error up to half of the shared output budget. */
static void fyai_shell_split_budget(size_t budget, size_t err_len,
				    size_t *out_bytes, size_t *err_bytes)
{
	size_t err_keep;

	if (!budget) {
		*out_bytes = 0;
		*err_bytes = 0;
		return;
	}
	err_keep = err_len < budget / 2 ? err_len : budget / 2;
	*err_bytes = err_keep ? err_keep : 1;
	*out_bytes = budget - err_keep;
}

/* Run on a PTY and return owned, bounded screen text and status. */
static char *fyai_shell_tty_run(struct fyai_ctx *ctx, fy_generic call,
				const char *command, const char *workdir,
				const struct fyai_sandbox_spec *sandbox,
				unsigned int timeout_ms,
				struct fyai_terminal_result *result)
{
	struct fyai_terminal_opts opts = {};
	size_t budget;
	char *text;
	int rc;

	budget = fyai_shell_output_bytes(ctx, call);
	opts.workdir = workdir;
	opts.timeout_ms = timeout_ms;
	opts.max_bytes = budget;
	opts.output_fn = fyai_shell_output;
	opts.output_data = ctx;
	opts.term = ctx->cfg->shell_tty_term;
	opts.shell = fyai_shell_shell_requested(ctx, call);
	opts.login = fyai_shell_login_requested(ctx, call);
	fyai_shell_tty_size(ctx, call, &opts.rows, &opts.cols);

	rc = fyai_terminal_session_run(ctx, command, sandbox, &opts, result);
	fyai_shell_live_close(ctx);
	if (rc && result->start.stage != FYAI_CHILD_STAGE_NONE)
		return strdup("");
	fyai_error_check(ctx, !rc, err,
			 "shell: could not run the command on a terminal");

	if (result->binary) {
		rc = asprintf(&text, "binary output: %zu bytes",
			      result->raw_bytes);
		fyai_error_check(ctx, rc >= 0, err,
				 "shell: could not format binary terminal output");
		if (!ctx->cfg->markdown)
			fyai_report(ctx, "%s\n", text);
		return text;
	}
	text = fyai_shell_bound_alloc(result->output, budget);
	if (!text)
		text = strdup(result->output ? result->output : "");
	fyai_error_check(ctx, text, err,
			 "shell: could not retain terminal output");
	return text;

err:
	return NULL;
}

/* A command in the background is kept in the parent: it returns at once. */
static bool fyai_shell_background_requested(fy_generic args)
{
	return fy_get(args, "background", false);
}

static char *fyai_run_shell_text(struct fyai_ctx *ctx, fy_generic args,
				 bool *okp)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct shell_command_result result = {};
	struct shell_command_opts opts = {};
	struct fyai_buf buf = {};
	struct fyai_shell_sandbox sb;
	const struct fyai_sandbox_spec *sandbox;
	fy_generic command, workdir;
	size_t budget, out_bytes, err_bytes;
	char why_buf[FYAI_CHILD_START_TEXT_MAX];
	const char *start_why;
	const char *msg;
	char *bounded;
	char *ret = NULL;
	int rc;
	struct fyai_terminal_result tty_result = {};
	char *tty_text;

	*okp = false;
	/* The invocation keeps a command in the background; no child runs it. */
	if (!ctx->cfg->tool_child && fy_get(args, "background", false))
		return fyai_monitor_background(ctx, args, okp);
	if (fyai_shell_sandbox_begin(ctx, &sb, &sandbox))
		return NULL;

	command = fy_get(args, "command", fy_invalid);
	workdir = fy_get(args, "workdir", fy_invalid);
	opts.workdir = fy_castp(&workdir, (const char *)NULL);
	opts.timeout_ms = fyai_shell_timeout_ms(ctx, args, false);
	opts.shell = fyai_shell_shell_requested(ctx, args);
	opts.login = fyai_shell_login_requested(ctx, args);
	if (fyai_shell_tty_requested(ctx, args)) {
		tty_text = fyai_shell_tty_run(ctx, args, fy_castp(&command, ""),
					      opts.workdir, sandbox,
					      opts.timeout_ms, &tty_result);
		fyai_error_check(ctx, tty_text, out,
				 "shell: command produced no terminal result");

		rc = fyai_buf_append(&buf, tty_text);
		free(tty_text);
		fyai_error_check(ctx, !rc, out,
				 "shell: could not retain terminal output");
		if (tty_result.binary) {
			rc = fyai_buf_append(&buf, "\n");
			fyai_error_check(ctx, !rc, out,
					 "shell: could not finish binary output");
		}

		start_why = fyai_child_start_text(&tty_result.start,
						  opts.shell, opts.workdir,
						  why_buf, sizeof(why_buf));
		if (tty_result.timed_out) {
			msg = fy_sprintfa(
				"\ntool error: command timed out after %u ms\n",
				opts.timeout_ms);
		} else if (tty_result.signaled) {
			if (fyai_interrupt_pending(ctx) || tty_result.cancelled)
				msg = "\ntool error: interrupted\n";
			else
				msg = fy_sprintfa(
					"\ntool error: command killed by signal %d\n",
					tty_result.signal);
		} else if (start_why) {
			/*
			 * The child did not run the
			 * program, so the status is not
			 * the answer of a program: say what stopped it.
			 */
			msg = fy_sprintfa("\ntool error: %s\n", start_why);
		} else if (tty_result.exit_code == FYAI_SHELL_EXIT_WORKDIR &&
			   opts.workdir) {
			msg = fy_sprintfa(
				"\ntool error: cannot enter workdir %s\n",
				opts.workdir);
		} else if (tty_result.exit_code) {
			msg = fy_sprintfa(
				"\ntool error: " FYAI_SHELL_EXIT_FMT "\n",
				tty_result.exit_code);
		} else {
			msg = NULL;
			*okp = true;
		}
		if (msg && fyai_buf_append(&buf, msg))
			goto out;

		ret = buf.data;
		buf.data = NULL;
		goto out;
	}

	/* A program that draws on a pipe gets the screen that a terminal run would. */
	fyai_shell_tty_size(ctx, args, &opts.rows, &opts.cols);
	opts.max_bytes = fyai_shell_output_bytes(ctx, args);
	if (run_shell_command_capture_cb(ctx, fy_castp(&command, ""), &result,
					 fyai_shell_output, ctx, sandbox,
					 &opts))
		goto out;
	fyai_shell_live_close(ctx);

	budget = fyai_shell_output_bytes(ctx, args);
	fyai_shell_split_budget(budget, result.stderr_len, &out_bytes,
				&err_bytes);

	if (fyut_data_is_binary(result.stdout_data, result.stdout_len)) {
		msg = fy_sprintfa("binary output: %zu bytes\n",
				  result.stdout_len);
		if (!cfg->markdown)
			fyai_report(ctx, "%s", msg);
		if (fyai_buf_append(&buf, msg))
			goto out;
	} else {
		bounded = fyai_shell_bound_alloc(result.stdout_data, out_bytes);
		rc = fyai_buf_append(&buf, bounded ? bounded :
						  result.stdout_data);
		free(bounded);
		if (rc)
			goto out;
	}

	if (fyut_data_is_binary(result.stderr_data, result.stderr_len)) {
		msg = fy_sprintfa("binary stderr: %zu bytes\n",
				  result.stderr_len);
		if (!cfg->markdown)
			fyai_report(ctx, "%s", msg);
		if (fyai_buf_append(&buf, msg))
			goto out;
	} else {
		bounded = fyai_shell_bound_alloc(result.stderr_data, err_bytes);
		rc = fyai_buf_append(&buf, bounded ? bounded :
						  result.stderr_data);
		free(bounded);
		if (rc)
			goto out;
	}

	if (result.signaled) {
		if (result.timed_out)
			msg = fy_sprintfa(
				"\ntool error: command timed out after %u ms\n",
				opts.timeout_ms);
		else if (fyai_interrupt_pending(ctx))
			msg = "\ntool error: interrupted\n";
		else
			msg = fy_sprintfa(
				"\ntool error: command killed by signal %d\n",
				result.signal);
		if (fyai_buf_append(&buf, msg))
			goto out;
	} else if (result.exit_code) {
		start_why = fyai_child_start_text(&result.start, opts.shell,
						  opts.workdir, why_buf,
						  sizeof(why_buf));
		if (start_why)
			/*
			 * The child did not run the
			 * program, so the status is not
			 * the answer of a program: say what stopped it.
			 */
			msg = fy_sprintfa("\ntool error: %s\n", start_why);
		else if (result.exit_code == FYAI_SHELL_EXIT_WORKDIR &&
			 opts.workdir)
			msg = fy_sprintfa(
				"\ntool error: cannot enter workdir %s\n",
				opts.workdir);
		else
			msg = fy_sprintfa(
				"\ntool error: " FYAI_SHELL_EXIT_FMT "\n",
				result.exit_code);
		if (fyai_buf_append(&buf, msg))
			goto out;
	} else {
		*okp = true;
	}

	ret = buf.data;
	buf.data = NULL;
out:
	fyai_shell_live_close(ctx);
	fyai_shell_sandbox_end(&sb);
	free(buf.data);
	fyai_terminal_result_cleanup(&tty_result);
	shell_command_result_cleanup(&result);
	return ret;
}

static fy_generic fyai_run_shell_command(struct fyai_ctx *ctx, fy_generic args,
					 bool *okp)
{
	return fyai_tool_take_text(ctx, fyai_run_shell_text(ctx, args, okp));
}

/*
 * Execute the `ask_user` tool: put the questions of the model to the user and
 * return their answers as the tool result. The input area of the page, a
 * parent invocation, --answer values, or a terminal line can supply them. When
 * no answer can be read, the model is told the user did not answer so it can
 * proceed.
 */
fy_generic fyai_ask_declined(struct fyai_ctx *ctx)
{
	return fyai_ask_result(ctx->transient->gb, fy_invalid, NULL, 0);
}

/* Ask the parent to present the questions of a delegated sub-agent. */
static fy_generic fyai_ask_user_upward(struct fyai_ctx *ctx,
				       fy_generic questions)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyrpc_request *req;
	fy_generic result = fy_invalid;
	fy_generic params;

	fyai_agents_activity(ctx, "waiting for input");
	params = fy_mapping(gb, "questions", questions, "branch",
			    fyai_ctx_branch(ctx));
	req = fyrpc_request_submit(ctx->jobs->rpc, "user/ask", params,
				   fyrpc_conn_next_id(ctx->jobs->rpc),
				   false, NULL, NULL);
	if (!req) {
		fyai_error(ctx, "ask_user: could not put the questions to the "
			   "parent");
		return fy_value(gb, "tool error: the questions could not be "
				"asked");
	}
	/* The loop of this process serves the channel while it waits. */
	while (!fyrpc_request_done(req)) {
		if (fyai_event_loop_step(fyai_ctx_loop(ctx), -1) < 0)
			break;
	}
	if (fyrpc_request_ok(req) &&
	    fy_is_mapping(fyrpc_request_result(req)))
		result = fy_gb_internalize(gb, fyrpc_request_result(req));
	fyrpc_request_destroy(req);
	fyai_agents_activity(ctx, "running");
	if (!fy_is_valid(result)) {
		fyai_error(ctx, "ask_user: the parent did not answer");
		return fyai_ask_declined(ctx);
	}
	return result;
}

/*
 * An `ask_user` call that the input area of the page answers. The call is
 * settled from the callback of fyai_ask_open(): nothing steps the loop to wait
 * for the user. The result lives in the builder of the call, because the
 * transient builder can go before the user answers.
 */
struct fyai_ask_call {
	struct fyai_ctx *ctx;
	struct fy_generic_builder *gb;
	fy_generic questions;
	fy_generic result;
	void (*notify)(void *userdata);
	void *userdata;
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX];
	size_t n;
	bool done;
	bool given;
	bool failed;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_ask_call_ctx(const struct fyai_ask_call *o)
{
	return o->ctx;
}

/* Build the result of the call from the replies, or from none. */
static void fyai_ask_call_settle(struct fyai_ask_call *c)
{
	struct fyai_ctx *ctx = fyai_ask_call_ctx(c);
	const char *text;
	char *echo;

	if (c->failed)
		fyai_error(ctx, "ask_user: could not keep the answer");
	echo = fyai_ask_echo(c->questions, c->given ? c->replies : NULL, c->n);
	if (echo)
		fyai_report(ctx, "\n%s", echo);
	free(echo);
	c->result = fyai_ask_result(c->gb, c->questions,
				    c->given ? c->replies : NULL, c->n);
	/* A function tool gives the model text, as fyai_tool_result_text() does. */
	if (fy_is_mapping(c->result) || fy_is_sequence(c->result)) {
		text = fyut_emit_json_string(c->gb, c->result);
		c->result = fy_value(c->gb, text ? text :
				     "tool error: could not format the result");
	}
	fyai_ask_replies_free(c->replies, c->n);
	c->n = 0;
	c->done = true;
}

static void fyai_ask_call_replied(void *user,
				  const struct fyai_ask_reply *replies,
				  size_t n)
{
	struct fyai_ask_call *c = user;
	size_t i;

	if (replies) {
		c->given = true;
		for (i = 0; i < n; i++) {
			c->replies[i].selected = replies[i].selected;
			if (!replies[i].other)
				continue;
			c->replies[i].other = strdup(replies[i].other);
			c->failed |= !c->replies[i].other;
		}
		c->n = n;
	}
	fyai_ask_call_settle(c);
	if (c->notify)
		c->notify(c->userdata);
}

struct fyai_ask_call *fyai_ask_call_start(struct fyai_ctx *ctx, fy_generic args,
					  void (*notify)(void *userdata),
					  void *userdata)
{
	struct fy_generic_builder_cfg bcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_ask_call *c;
	char why[160];
	int rc;

	if (fyai_agent_delegated(ctx) || ctx->turn->answer_next < cfg->answer_count ||
	    !fyai_ui_ask_available(ctx) || fyai_asks_background(args) ||
	    !fyai_skill_tool_allowed(ctx, "ask_user"))
		return NULL;
	c = calloc(1, sizeof(*c));
	fyai_error_check(ctx, c, err_out, "ask_user: cannot keep the call");
	c->ctx = ctx;
	c->notify = notify;
	c->userdata = userdata;
	c->gb = fy_generic_builder_create(&bcfg);
	fyai_error_check(ctx, c->gb, err_free,
			 "ask_user: cannot make the builder of the call");
	args = fyai_tool_args_normalize(ctx->transient->gb, "ask_user", args);
	c->questions = fyai_ask_normalize(c->gb, args, why, sizeof(why));
	/* The text path reports a question that is not valid. */
	if (fy_is_invalid(c->questions))
		goto err_free;
	rc = fyai_ask_open(ctx, c->questions, NULL, fyai_ask_call_replied, c);
	if (rc)
		goto err_free;
	return c;
err_free:
	fyai_ask_call_destroy(c);
err_out:
	return NULL;
}

bool fyai_ask_call_done(const struct fyai_ask_call *c)
{
	return c && c->done;
}

fy_generic fyai_ask_call_result(const struct fyai_ask_call *c)
{
	return c && c->done ? c->result : fy_invalid;
}

/* Take the questions back and give the model the declined result. */
void fyai_ask_call_cancel(struct fyai_ask_call *c)
{
	if (!c || c->done)
		return;
	fyai_ask_close(fyai_ask_call_ctx(c), c);
	c->notify = NULL;
	fyai_ask_call_settle(c);
}

void fyai_ask_call_destroy(struct fyai_ask_call *c)
{
	if (!c)
		return;
	if (!c->done)
		fyai_ask_close(fyai_ask_call_ctx(c), c);
	fyai_ask_replies_free(c->replies, c->n);
	if (c->gb)
		fy_generic_builder_destroy(c->gb);
	free(c);
}

/*
 * Read the answers of a terminal that has no page: each question is
 * written, and its answer is the next --answer value or a line from the
 * terminal. A blank line declines every question.
 */
static fy_generic fyai_ask_user_lines(struct fyai_ctx *ctx, fy_generic questions,
				      const char *from)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX] = { 0 };
	fy_generic question, result;
	bool declined = false;
	const char *a;
	char *line, *text;
	size_t n = 0;
	int rc;

	fy_foreach(question, questions) {
		text = fyai_ask_text(question);
		if (!text) {
			fyai_error(ctx, "ask_user: cannot format a question");
			declined = true;
			break;
		}
		/* A sub-agent that asks is named. */
		if (from && *from && !n)
			fyai_report(ctx, "\nthe sub-agent '%s' asks:", from);
		if (ansi_color_on(cfg->color, STDERR_FILENO))
			fyai_report(ctx, "\n" FYAI_ANSI_BOLD "%s" FYAI_ANSI_RESET,
				    text);
		else
			fyai_report(ctx, "\n%s", text);
		free(text);

		/*
		 * Batch use: --answer values are consumed in order, one per
		 * question, instead of prompting. Echo the consumed answer so
		 * the transcript still reads sensibly.
		 */
		if (ctx->turn->answer_next < cfg->answer_count) {
			a = cfg->answers[ctx->turn->answer_next++];
			fyai_report(ctx, "> %s\n", a);
			line = strdup(a ? a : "");
		} else if (!terminal_is_tty(STDIN_FILENO)) {
			/*
			 * Nobody can be prompted, so an expected answer
			 * cannot be obtained. Flag the run to abort rather
			 * than let the model proceed on a guess.
			 */
			fyai_error(ctx, "ask_user: an answer is expected but none is "
				   "available (non-interactive; supply --answer)");
			ctx->turn->ask_abort = true;
			fyai_ask_replies_free(replies, n);
			return fy_value(ctx->transient->gb, "tool error: no answer "
					"available (non-interactive)");
		} else {
			/* Editable input via linenoise. */
			line = fyai_readline(ctx, "> ");
		}
		if (!line) {
			declined = true;
			break;
		}
		rc = fyai_ask_reply_from_line(question, line, &replies[n]);
		free(line);
		if (rc) {
			fyai_error(ctx, "ask_user: could not retain the answer");
			declined = true;
			break;
		}
		if (!fyai_ask_reply_given(&replies[n])) {
			declined = true;
			break;
		}
		n++;
	}
	result = fyai_ask_result(ctx->transient->gb, questions,
				 declined ? NULL : replies, n);
	fyai_ask_replies_free(replies, n);
	return result;
}

/* Ask the user, for the sub-agent @from when it is not NULL. */
fy_generic fyai_ask_user_from(struct fyai_ctx *ctx, fy_generic args,
			      const char *from)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic questions, gname, result;
	const char *name;
	char why[160];

	questions = fyai_ask_normalize(ctx->transient->gb, args, why, sizeof(why));
	if (fy_is_invalid(questions))
		return fy_value(ctx->transient->gb,
				fy_sprintfa("tool error: ask_user: %s", why));
	if (!from && fyai_agent_delegated(ctx) && ctx->jobs->rpc)
		return fyai_ask_user_upward(ctx, questions);

	/*
	 * A question that the page answers is an entry of the tool group
	 * (fyai_ask_call_start()); only a background question starts here.
	 */
	if (!from && ctx->turn->answer_next >= cfg->answer_count &&
	    fyai_ui_ask_available(ctx) && fyai_asks_background(args)) {
		gname = fy_get(args, "name", fy_invalid);
		name = fy_castp(&gname, "");
		result = fyai_asks_start(ctx->askq, ctx->transient->gb, name,
					 questions);
		if (fy_is_invalid(result))
			return fy_value(ctx->transient->gb, "tool error: "
					"the questions could not be asked");
		return result;
	}
	return fyai_ask_user_lines(ctx, questions, from);
}

static fy_generic fyai_ask_user(struct fyai_ctx *ctx, fy_generic args)
{
	if (fyai_agent_delegated(ctx))
		return fy_value(ctx->transient->gb,
			"tool error: ask_user is available only in the root session; use ask_parent");
	return fyai_ask_user_from(ctx, args, NULL);
}

static fy_generic fyai_view_tool(struct fyai_ctx *ctx, fy_generic args, bool *okp);

static fy_generic fyai_list_tool(struct fyai_ctx *ctx, fy_generic args, bool *okp);

static fy_generic fyai_cancel_tool(struct fyai_ctx *ctx, fy_generic args,
				   bool *okp);

fy_generic fyai_execute_tool_call(struct fyai_ctx *ctx,
				  fy_generic tool_call, bool *okp)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct shell_command_result shell_result = {};
	struct shell_command_opts shell_opts = {};
	struct fyai_shell_sandbox sb;
	const struct fyai_sandbox_spec *sandbox;
	const char *name;
	fy_generic type;
	fy_generic args;
	fy_generic result_generic;
	fy_generic action;
	fy_generic commands;
	fy_generic outputs;
	fy_generic command;
	fy_generic output;
	const char *out_text;
	const char *err_text;
	fy_generic out_val, err_val;
	fy_generic outcome;
	size_t out_bytes, err_bytes;
	char *bounded;
	struct fyai_terminal_result tty_result = {};
	char *tty_text;
	bool tty_call;

	*okp = false;
	type = fy_get(tool_call, "type");
	if (fy_equal(type, "shell_call") &&
	    !fyai_skill_tool_allowed(ctx, "shell"))
		return fy_value(ctx->transient->gb,
				"tool error: shell is not one of the tools of "
				"this skill");
	if (fy_equal(type, "shell_call")) {

		action = fy_get(tool_call, "action");
		commands = fy_get(action, "commands");
		shell_opts.timeout_ms = fyai_shell_timeout_ms(ctx, tool_call,
							      true);
		tty_call = fyai_shell_tty_requested(ctx, action);
		shell_opts.shell = fyai_shell_shell_requested(ctx, action);
		shell_opts.login = fyai_shell_login_requested(ctx, action);
		fyai_shell_tty_size(ctx, action, &shell_opts.rows, &shell_opts.cols);
		shell_opts.max_bytes = fyai_shell_output_bytes(ctx, action);
		outputs = fy_seq_empty;
		if (fyai_shell_sandbox_begin(ctx, &sb, &sandbox))
			return fy_value(ctx->transient->gb,
					"tool error: invalid sandbox configuration");
		*okp = true;

		fy_foreach(command, commands) {
			if (tty_call) {
				/* Put the PTY screen in stdout and leave stderr empty. */
				tty_text = fyai_shell_tty_run(ctx, action,
						fy_castp(&command, ""), NULL,
						sandbox, shell_opts.timeout_ms,
						&tty_result);
				if (!tty_text) {
					fyai_shell_sandbox_end(&sb);
					return fy_value(ctx->transient->gb,
						"tool error: failed to run shell command on a terminal");
				}
				out_val = fy_gb_internalize(ctx->transient->gb,
							    fy_value(tty_text));
				free(tty_text);
				outcome = tty_result.timed_out ?
					fy_mapping(
						"type", "timeout",
						"timeout_ms",
						(long long)shell_opts.timeout_ms) :
					tty_result.signaled ?
					fy_mapping(
						"type", "signal",
						"signal", tty_result.signal) :
					fy_mapping(
						"type", "exit",
						"exit_code",
						tty_result.exit_code);
				output = fy_mapping("stdout", out_val,
						    "stderr", "",
						    "outcome", outcome);
				outputs = fy_append(outputs, output);
				if (tty_result.signaled || tty_result.exit_code)
					*okp = false;
				fyai_terminal_result_cleanup(&tty_result);
				continue;
			}
			if (run_shell_command_capture_cb(ctx,
							 fy_castp(&command, ""),
							 &shell_result,
							 fyai_shell_output,
							 ctx, sandbox,
							 &shell_opts)) {
				fyai_shell_live_close(ctx);
				fyai_shell_sandbox_end(&sb);
				return fy_value(ctx->transient->gb, "tool error: failed to run shell command");
			}
			fyai_shell_live_close(ctx);

			fyai_shell_split_budget(
				fyai_shell_output_bytes(ctx, action),
				shell_result.stderr_len, &out_bytes,
				&err_bytes);

			/* Internalize bounded streams before their buffers are freed. */
			out_text = shell_result.stdout_data;
			bounded = fyai_shell_bound_alloc(out_text, out_bytes);
			out_val = fy_gb_internalize(ctx->transient->gb,
					fy_value(bounded ? bounded : out_text));
			free(bounded);
			if (fyut_data_is_binary(shell_result.stdout_data,
						shell_result.stdout_len)) {
				out_text = fy_sprintfa("binary output: %zu bytes",
						       shell_result.stdout_len);
				if (!cfg->markdown)
					fyai_report(ctx, "%s\n", out_text);
				out_val = fy_value(out_text);
			}
			err_text = shell_result.stderr_data;
			bounded = fyai_shell_bound_alloc(err_text, err_bytes);
			err_val = fy_gb_internalize(ctx->transient->gb,
					fy_value(bounded ? bounded : err_text));
			free(bounded);
			if (fyut_data_is_binary(shell_result.stderr_data,
						shell_result.stderr_len)) {
				err_text = fy_sprintfa("binary stderr: %zu bytes",
						       shell_result.stderr_len);
				err_val = fy_value(err_text);
			}

			/*
			 * Report a timeout when the command reaches its time
			 * limit. Do not report the termination signal.
			 */
			output = fy_mapping(
				"stdout", out_val,
				"stderr", err_val,
				"outcome", shell_result.timed_out ?
					fy_mapping(
						"type", "timeout",
						"timeout_ms",
						(long long)shell_opts.timeout_ms) :
					shell_result.signaled ?
					fy_mapping(
						"type", "signal",
						"signal", shell_result.signal) :
					fy_mapping(
						"type", "exit",
						"exit_code",
						shell_result.exit_code));
			outputs = fy_append(outputs, output);
			if (shell_result.signaled || shell_result.exit_code)
				*okp = false;
			shell_command_result_cleanup(&shell_result);
		}
		fyai_shell_sandbox_end(&sb);
		result_generic = outputs;
		goto out;
	}

	name = fy_get(tool_call, "name", "");
	args = fyai_tool_call_args(ctx, tool_call);
	if (fy_is_invalid(args))
		return fy_value(ctx->transient->gb, "tool error: invalid JSON arguments");
	if (!fyai_skill_tool_allowed(ctx, fyai_tool_name_canonical(name)))
		return fy_value(ctx->transient->gb,
				fy_sprintfa("tool error: %s is not one of the "
					    "tools of this skill", name));
	/* A tool group submits an MCP call; no call runs one here. */
	if (fyai_mcp_tool_name(name))
		return fy_value(ctx->transient->gb,
				"tool error: MCP calls run in a tool group");

	result_generic = fyai_tool_run_one(ctx, name, args, okp);
	/* Retain the resolved patch for display. */
	if (ctx->jobs->patch_display)
		fyai_patch_display_record(ctx, tool_call, ctx->jobs->patch_display);
out:
	result_generic = fy_gb_internalize(ctx->transient->gb, result_generic);
	if (fy_is_invalid(result_generic))
		fyai_error(ctx, "could not retain the tool result");
	return result_generic;
}

/*
 * The result of a function tool is text: the APIs take a string as the output of
 * a function call and refuse an object. A tool that builds a structure gives it
 * to the model as its compact JSON.
 */
static fy_generic fyai_tool_result_text(struct fyai_ctx *ctx, fy_generic result)
{
	const char *text;

	if (!fy_is_mapping(result) && !fy_is_sequence(result))
		return result;
	text = fyut_emit_json_string(ctx->transient->gb, result);
	if (!text) {
		fyai_error(ctx, "could not format the tool result");
		return fy_value(ctx->transient->gb, "tool error: could not format the result");
	}
	return fy_value(ctx->transient->gb, text);
}

/*
 * Compute the line window for a read_file call from the truncation note
 * written by fyai_read_file_tool(). Without a note, the result covers the
 * whole file or its tail starting at @offset. Byte-offset reads without a
 * note, binary files, and empty-window notices omit the meter.
 */
static void tool_read_file_meter(fy_generic args, const char *result,
				 struct fyai_tool_meter *m)
{
	long long first, last, total, offset;
	const char *format = fy_get(args, "format", ""), *p, *q;
	size_t bytes, from, to, all;

	if (!result)
		return;
	/* A binary file, an image, or a window of bytes counts bytes. */
	if (!strncmp(result, "binary file: ", 13) &&
	    sscanf(result, "binary file: %zu bytes", &bytes) == 1) {
		*m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_BYTES,
					       .first = 0, .last = (long long)bytes,
					       .total = (long long)bytes };
		return;
	}
	if (!strncmp(result, "image: ", 7) && (p = strrchr(result, '(')) &&
	    sscanf(p, "(%zu bytes)", &bytes) == 1) {
		*m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_BYTES,
					       .first = 0, .last = (long long)bytes,
					       .total = (long long)bytes };
		return;
	}
	if (!strcmp(format, "hex") || !strcmp(format, "base64")) {
		for (p = NULL, q = result; (q = strstr(q, "[fyai: bytes ")); q++)
			p = q;
		if (p && sscanf(p, "[fyai: bytes %zu-%zu of %zu", &from, &to,
				&all) == 3)
			*m = (struct fyai_tool_meter){
				.kind = FYAI_TOOL_METER_BYTES,
				.first = (long long)from,
				.last = (long long)to + 1,
				.total = (long long)all };
		return;
	}
	if (read_note_parse(result, &first, &last, &total)) {
		if (!strncmp(result, "[fyai: ", 7))
			return;
		if (fy_get(args, "offset_bytes", -1LL) >= 0)
			return;
		offset = fy_get(args, "offset", 0LL);
		first = offset > 1 ? offset : 1;
		last = first + text_lines(result) - 1;
		total = last;
	}
	*m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_LINES,
				       .first = first, .last = last,
				       .total = total };
}

/*
 * Count lines added and removed by a patch. A "--- " line followed by a
 * "+++ " line is a unified-diff file header and counts as neither.
 */
static void tool_apply_patch_meter(fy_generic args, const char *result,
				   struct fyai_tool_meter *m)
{
	fy_generic gpatch = fy_get(args, "patch");
	const char *patch, *p, *next;
	long long added = 0, removed = 0;

	(void)result;
	patch = fy_castp(&gpatch, "");
	for (p = patch; *p; p = next) {
		next = text_next_line(p);
		if (!strncmp(p, "--- ", 4) && !strncmp(next, "+++ ", 4))
			next = text_next_line(next);
		else if (*p == '+')
			added++;
		else if (*p == '-')
			removed++;
	}
	*m = (struct fyai_tool_meter){ .kind = FYAI_TOOL_METER_DIFF,
				       .added = added, .removed = removed };
}

/* The tools whose behaviour is a short function of the arguments. */
/*
 * The result for an image file: its words, then the image as a part, which a
 * grammar carries in the way it has. The part is built in the transient
 * builder, which the result is copied from. fy_invalid when the file is not
 * an image or is too large; the text result then stands.
 */
static fy_generic read_image_result(struct fyai_ctx *ctx, const char *path)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	struct fyai_media_image image;
	const char *base;
	char label[32], *text;
	fy_generic part, words;
	int fd;

	enum fyai_media_type type;
	char *head;
	size_t len;

	/* Only the head is read to find out whether the file is an image. */
	head = fyut_read_file_bytes(path, 0, 32, &len, NULL);
	if (!head || fyai_media_sniff(head, len, &type)) {
		free(head);
		return fy_invalid;
	}
	free(head);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return fy_invalid;
	base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if (fyai_media_image_read(NULL, gb, fd, ctx->cfg->media_max_bytes > 0 ?
				  (uint64_t)ctx->cfg->media_max_bytes : 0,
				  NULL, base, &image)) {
		close(fd);
		return fy_invalid;
	}
	close(fd);
	part = fyai_media_image_part(gb, &image);
	fyai_size_label(label, sizeof(label), (long long)image.bytes);
	text = NULL;
	if (asprintf(&text, "image: %s, %s %ux%u, %s (%llu bytes)", base,
		     fyai_media_type_name(image.type), image.width,
		     image.height, label, (unsigned long long)image.bytes) < 0)
		text = NULL;
	words = text ? fy_mapping(gb, "type", FYAI_MEDIA_PART_TEXT,
				  "text", text) : fy_invalid;
	free(text);
	fyai_media_image_release(&image);
	if (!fy_is_valid(part) || !fy_is_valid(words))
		return fy_invalid;
	return fy_sequence(gb, words, part);
}

static fy_generic tool_read_file(struct fyai_ctx *ctx, fy_generic args,
				 bool *okp)
{
	const char *path = fy_get(args, "path", "");
	char *result;
	fy_generic image;

	/* An image goes to a model that reads images, as an image. */
	if (ctx->cfg->image_input_supported && !*(const char *)fy_get(args, "format", "")) {
		image = read_image_result(ctx, path);
		if (fy_is_valid(image)) {
			*okp = true;
			return image;
		}
	}
	result = fyai_read_file_tool(ctx, args);

	*okp = result != NULL;
	return fyai_tool_take_text(ctx, result);
}

static fy_generic tool_write_file(struct fyai_ctx *ctx, fy_generic args,
				  bool *okp)
{
	const char *path, *content, *encoding;
	unsigned char *bytes = NULL;
	size_t len = 0;
	bool encoded;
	int rc, err;

	path = fy_get(args, "path", "");
	content = fy_get(args, "content", "");
	encoding = fy_get(args, "encoding", "");
	encoded = !strcmp(encoding, "base64") || !strcmp(encoding, "hex");
	if (encoded) {
		/* The bytes are decoded before the file is touched. */
		bytes = *content ? (encoding[0] == 'b' ?
				    fyai_base64_decode(content, &len) :
				    fyai_hex_decode(content, &len)) : NULL;
		if (*content && !bytes) {
			*okp = false;
			return fy_stringf(ctx->transient->gb,
					  "tool error: write %s: content is "
					  "not %s", path, encoding);
		}
	}
	/* The directories above the file are made, as apply_patch makes them. */
	rc = fyai_patch_ensure_parent_dir(path);
	if (!rc)
		rc = encoded ? fyut_write_file_bytes(path, bytes, len) :
			       write_text_file(path, content);
	free(bytes);
	err = errno;
	*okp = !rc;
	if (rc)
		return fy_stringf(ctx->transient->gb, "tool error: write %s: %s",
				  path, strerror(err));
	return fy_value(ctx->transient->gb, "ok");
}

static fy_generic tool_apply_patch(struct fyai_ctx *ctx, fy_generic args,
				   bool *okp)
{
	const char *content = fy_get(args, "patch", "");
	char *result;

	/* Resolve the patch before it changes the pre-image. */
	free(ctx->jobs->patch_display);
	ctx->jobs->patch_display = fyai_patch_to_unified_diag(fyai_ctx_diag(ctx), content);
	result = fyai_apply_patch_text_diag(fyai_ctx_diag(ctx), content);
	*okp = result && strncmp(result, "tool error:", 11);
	return fyai_tool_take_text(ctx, result);
}

static fy_generic tool_project_view(struct fyai_ctx *ctx, fy_generic args,
				    bool *okp)
{
	return fyai_tool_result_text(ctx, fyai_view_tool(ctx, args, okp));
}

static fy_generic tool_list(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	return fyai_tool_result_text(ctx, fyai_list_tool(ctx, args, okp));
}

static char *tool_list_format(struct fyai_ctx *ctx,
			      struct fy_generic_builder *gb, fy_generic args,
			      const char *result)
{
	static const char *const kinds[] = {
		"agents", "views", "shells", "waits", "monitors",
		"daemons", "questions", "messages", "sources",
	};
	fy_generic data, rows, shown, row, opts;
	char *out = NULL, *table;
	const char *kind = fy_get(args, "kind", "");
	size_t len = 0, i, n, j;
	FILE *mf;
	bool any = false;

	(void)ctx;
	data = fyut_parse_json_string(gb, result);
	if (!fy_is_mapping(data))
		return NULL;
	mf = open_memstream(&out, &len);
	if (!mf)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(kinds); i++) {
		rows = fy_get(data, kinds[i], fy_invalid);
		if (!fy_is_sequence(rows))
			continue;
		n = fy_len(rows);
		if (!n && (!*kind || strcmp(kind, kinds[i])))
			continue;
		if (any)
			fputc('\n', mf);
		fprintf(mf, "**%c%s**\n\n", toupper((unsigned char)kinds[i][0]),
			kinds[i] + 1);
		shown = fy_sequence(gb);
		j = 0;
		fy_foreach(row, rows) {
			if (j++ == 30)
				break;
			shown = fy_append(gb, shown, row);
		}
		opts = fy_mapping(gb, "empty", "none");
		table = fyai_generic_markdown_source(opts, shown);
		if (table) {
			fputs(table, mf);
			free(table);
		}
		if (n > 30)
			fprintf(mf, "\n_%zu more._\n", n - 30);
		any = true;
	}
	if (!any)
		fputs("_Nothing to list._\n", mf);
	if (fclose(mf)) {
		free(out);
		return NULL;
	}
	return out;
}

static char *tool_project_view_format(struct fyai_ctx *ctx,
				      struct fy_generic_builder *gb,
				      fy_generic args, const char *result)
{
	fy_generic data, rows, shown, row, opts, keys;
	const char *action = fy_get(args, "action", "");
	char *out = NULL, *table;
	size_t len = 0, n = 0, total;
	FILE *mf;

	(void)ctx;
	data = fyut_parse_json_string(gb, result);
	rows = fy_get(data, "changes", fy_invalid);
	if (!fy_is_mapping(data) || !fy_is_sequence(rows))
		return NULL;
	total = fy_len(rows);
	mf = open_memstream(&out, &len);
	if (!mf)
		return NULL;
	if (!strcmp(action, "apply"))
		fprintf(mf, "%lld applied · %lld satisfied · %lld conflicts · %lld skipped\n\n",
			fy_get(data, "applied", 0LL), fy_get(data, "satisfied", 0LL),
			fy_get(data, "conflicts", 0LL), fy_get(data, "skipped", 0LL));
	shown = fy_sequence(gb);
	fy_foreach(row, rows) {
		if (n++ == 30)
			break;
		shown = fy_append(gb, shown, row);
	}
	keys = !strcmp(action, "apply") ?
		fy_sequence(gb, "path", "status", "action", "reason") :
		fy_sequence(gb, "path", "status");
	opts = fy_mapping(gb, "keys", keys, "empty", "no changes");
	table = fyai_generic_markdown_source(opts, shown);
	if (table) {
		fputs(table, mf);
		free(table);
	}
	if (total > 30)
		fprintf(mf, "\n_%zu more._\n", total - 30);
	if (fclose(mf)) {
		free(out);
		return NULL;
	}
	return out;
}

static fy_generic tool_ask_user(struct fyai_ctx *ctx, fy_generic args,
				bool *okp)
{
	fy_generic result = fyai_ask_user(ctx, args);

	*okp = !fy_is_string(result) ||
	       strncmp(fy_castp(&result, ""), "tool error:", 11) != 0;
	return fyai_tool_result_text(ctx, result);
}

/*
 * Execute the `todo_write` tool: replace the todo list of the branch with
 * the normalized list and publish it. The list is branch state, as the
 * configuration is, so a sub-agent branch inherits a copy of the list of
 * its parent and then diverges from it.
 */
static fy_generic tool_todo_write(struct fyai_ctx *ctx, fy_generic args,
				  bool *okp)
{
	fy_generic todos;
	char why[1024];

	todos = fyai_todo_normalize(ctx->transient->gb, args, why, sizeof(why));
	if (fy_is_invalid(todos)) {
		*okp = false;
		return fy_value(ctx->transient->gb,
				fy_sprintfa("tool error: todo_write: %s", why));
	}
	todos = fyai_todo_commit(ctx, ctx->transient->gb, todos);
	if (fy_is_invalid(todos)) {
		*okp = false;
		return fy_value(ctx->transient->gb,
				"tool error: the todo list was not stored");
	}
	*okp = true;
	return todos;
}

/*
 * Execute the `program_status` tool: publish the status the model reports.
 * The frontend shows it under the prompt and sends it to the terminal.
 */
static fy_generic tool_program_status(struct fyai_ctx *ctx, fy_generic args,
				      bool *okp)
{
	struct fyai_pstatus st;

	*okp = false;
	if (!fyai_pstatus_from_args(args, &st))
		return fy_value(ctx->transient->gb,
			"tool error: program_status: state is not idle, "
			"working, done, blocked, error or clear");
	/* A sub-agent tells its parent, which shows it on the head of the
	 * agent; the root run shows it under the prompt. */
	if (ctx->astate->execution)
		fyai_agents_pstatus_set(ctx, &st);
	else
		fyai_session_pstatus_set(ctx, &st);
	*okp = true;
	return fy_value(ctx->transient->gb, "status set");
}

static void tool_head_program_status(struct fyai_ctx *ctx, FILE *mf,
				     struct fy_generic_builder *gb,
				     fy_generic args, int preview_lines,
				     struct fyai_md_blocks *blocks)
{
	const char *state = fy_get(args, "state", "");
	const char *msg = fy_get(args, "message", "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**status** %s", state);
	if (*msg)
		fprintf(mf, ": %s", msg);
}

static void tool_head_todo_write(struct fyai_ctx *ctx, FILE *mf,
				 struct fy_generic_builder *gb, fy_generic args,
				 int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic todos = fy_get(args, "todos", fy_invalid);
	fy_generic first = fy_get_at(todos, 0);
	fy_generic gcontent = fy_get(first, "content", fy_invalid);

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	/* One row, as the head of every call is: the first item, and how
	 * many more there are. */
	fprintf(mf, "**todo** %s", fy_castp(&gcontent, ""));
	if (fy_len(todos) > 1)
		fprintf(mf, " (+%zu more)", fy_len(todos) - 1);
	fprintf(mf, "\n\n");
}

static void tool_head_list(struct fyai_ctx *ctx, FILE *mf,
			   struct fy_generic_builder *gb, fy_generic args,
			   int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic gc = fy_get(args, "kind");
	const char *c = fy_castp(&gc, "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**list** %s\n\n", *c ? c : "all");
}

static void tool_head_project_view(struct fyai_ctx *ctx, FILE *mf,
				   struct fy_generic_builder *gb,
				   fy_generic args, int preview_lines,
				   struct fyai_md_blocks *blocks)
{
	fy_generic gc = fy_get(args, "action"), gpath = fy_get(args, "name");
	fy_generic paths = fy_get(args, "paths", fy_invalid), item;
	const char *c = fy_castp(&gc, ""), *path = fy_castp(&gpath, "");
	bool first = true;

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**view %s**", *c ? c : "?");
	if (*path)
		fprintf(mf, " `%s`", path);
	fy_foreach(item, paths) {
		gc = item;
		fprintf(mf, "%s`%s`", first ? " " : ", ", fy_castp(&gc, ""));
		first = false;
	}
	if (fy_get(args, "dry_run", false))
		fprintf(mf, " (dry run)");
	fprintf(mf, "\n\n");
}

static void tool_head_ask_user(struct fyai_ctx *ctx, FILE *mf,
			       struct fy_generic_builder *gb, fy_generic args,
			       int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic questions = fy_get(args, "questions", fy_invalid);
	fy_generic gq, gn = fy_get(args, "name", fy_invalid);
	const char *name = fy_castp(&gn, "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	/* One row, as the head of every call is: the first question, and how
	 * many more there are. */
	gq = fy_get(fy_get_at(questions, 0), "question", fy_invalid);
	fprintf(mf, "**ask** %s", fy_castp(&gq, ""));
	if (fy_len(questions) > 1)
		fprintf(mf, " (+%zu more)", fy_len(questions) - 1);
	if (*name)
		fprintf(mf, " [%s]", name);
	fprintf(mf, "\n\n");
}

static void tool_head_cancel(struct fyai_ctx *ctx, FILE *mf,
			     struct fy_generic_builder *gb, fy_generic args,
			     int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic gname = fy_get(args, "name"), gkind = fy_get(args, "kind");
	const char *name = fy_castp(&gname, ""), *kind = fy_castp(&gkind, "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**cancel**%s%s%s%s%s\n\n", *kind ? " " : "", kind,
		*name ? " `" : "", name, *name ? "`" : "");
}

static void tool_head_agent_input(struct fyai_ctx *ctx, FILE *mf,
				  struct fy_generic_builder *gb, fy_generic args,
				  int preview_lines,
				  struct fyai_md_blocks *blocks)
{
	fy_generic gname = fy_get(args, "name");
	const char *name = fy_castp(&gname, "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**agent input**%s%s%s\n\n", *name ? " [" : "", name,
		*name ? "]" : "");
}

/*
 * A session or a tile shows the effect of the terminal tools, so they draw no
 * head of their own. The tools of the parent read its job and session tables,
 * which a forked job does not have.
 */
const struct fyai_tool_def fyai_tools_defs[] = {
	{ .name = "read_file", .run = tool_read_file,
	  .head = fyai_tool_head_read_file, .meter = tool_read_file_meter,
	  .flags = FYAI_TOOL_MARKED },
	{ .name = "write_file", .run = tool_write_file,
	  .head = fyai_tool_head_write_file, .flags = FYAI_TOOL_MARKED,
	  .effect = FYAI_TOOL_EFFECT_FILES },
	{ .name = "apply_patch", .run = tool_apply_patch,
	  .head = fyai_tool_head_apply_patch, .meter = tool_apply_patch_meter,
	  .flags = FYAI_TOOL_MARKED,
	  .effect = FYAI_TOOL_EFFECT_FILES },
	{ .name = "shell", .run = fyai_run_shell_command,
	  .head = fyai_tool_head_shell, .label = fyai_format_shell_label,
	  .in_parent = fyai_shell_background_requested,
	  .flags = FYAI_TOOL_MARKED | FYAI_TOOL_INSTANT | FYAI_TOOL_COMMAND_BODY,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "shell_input", .run = fyai_shell_input_tool,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_SILENT,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "shell_output", .run = fyai_shell_output_tool,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_SILENT },
	{ .name = "shell_close", .run = fyai_shell_close_tool,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_SILENT,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "cancel", .run = fyai_cancel_tool,
	  .head = tool_head_cancel, .flags = FYAI_TOOL_PARENT,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "agent_input", .run = fyai_agent_input_tool,
	  .head = tool_head_agent_input,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_NOT_FOR_CHILD,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "ask_user", .run = tool_ask_user, .head = tool_head_ask_user,
	  .format_result = fyai_ask_format,
	  .in_parent = fyai_asks_background,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_INSTANT |
		   FYAI_TOOL_ROOT_ONLY },
	{ .name = "project_view", .run = tool_project_view,
	  .head = tool_head_project_view,
	  .format_result = tool_project_view_format,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_NOT_FOR_CHILD,
	  .effect = FYAI_TOOL_EFFECT_PROCESS },
	{ .name = "todo_write", .run = tool_todo_write,
	  .head = tool_head_todo_write, .format_result = fyai_todo_format_result,
	  .flags = FYAI_TOOL_PARENT },
	{ .name = "program_status", .run = tool_program_status,
	  .head = tool_head_program_status,
	  .flags = FYAI_TOOL_PARENT | FYAI_TOOL_INSTANT },
	{ .name = "list", .run = tool_list, .head = tool_head_list,
	  .format_result = tool_list_format,
	  .flags = FYAI_TOOL_PARENT },
};
const size_t fyai_tools_defs_count = ARRAY_SIZE(fyai_tools_defs);

/*
 * Move a malloc'd result into the transient builder and free it. A NULL text
 * is a failure: the cause is errno.
 */
fy_generic fyai_tool_take_text(struct fyai_ctx *ctx, char *text)
{
	fy_generic result;

	if (!text)
		return fy_stringf(ctx->transient->gb, "tool error: %s",
				  strerror(errno));
	/*
	 * Internalize before freeing: fy_value() on a char * only references
	 * the buffer, since a long string is not copied into the scratch
	 * generic.
	 */
	result = fy_gb_internalize(ctx->transient->gb, fy_value(text));
	free(text);
	return result;
}

fy_generic fyai_tool_run_one(struct fyai_ctx *ctx, const char *name,
			     fy_generic args, bool *okp)
{
	const struct fyai_tool_def *def = fyai_tool_find(name);

	*okp = false;
	if (!def || !def->run)
		return fy_gb_internalize(ctx->transient->gb,
				fy_stringf("tool error: unknown tool %s", name));
	args = fyai_tool_args_normalize(ctx->transient->gb, name, args);
	if (fyai_shell_args_lack_command(name, args))
		return fy_value(ctx->transient->gb, FYAI_SHELL_NO_COMMAND);
	return def->run(ctx, args, okp);
}

/* Build the shell/tool sandbox spec from cfg and apply it to this process
 * irreversibly. Best-effort per spec->strict; a no-op when disabled. Marks
 * ctx->scope->sandbox_applied so inner steps do not re-derive/re-apply it. */
int fyai_tool_apply_sandbox(struct fyai_ctx *ctx)
{
	struct fyai_shell_sandbox sb;
	const struct fyai_sandbox_spec *spec;

	int rc = 0;

	if (fyai_shell_sandbox_begin(ctx, &sb, &spec))
		return -1;
	/* Fail closed: an unreported failure runs the tool unconfined. */
	if (spec)
		rc = fyai_sandbox_apply(spec);
	fyai_shell_sandbox_end(&sb);
	if (rc) {
		fyai_error(ctx, "sandbox: could not confine this process");
		return -1;
	}
	ctx->scope->sandbox_applied = true;
	return 0;
}

int fyai_tools_confine(struct fyai_ctx *ctx)
{
	return fyai_tool_apply_sandbox(ctx);
}

int fyai_tools_confine_native_view(struct fyai_ctx *ctx, const struct fyai_fsview *view)
{
	struct fyai_shell_sandbox sb;
	const struct fyai_sandbox_spec *configured;
	struct fyai_sandbox_spec policy = { 0 };
	const char *previous_project = ctx->cfg->view.project;
	const char *previous_scratch = ctx->cfg->view.scratch;
	const char **deny = NULL, *scratch;
	const char *slash = strrchr(view->execution, '/');
	size_t i, count;
	int rc, saved;

	if (!slash || ctx->scope->sandbox_applied) {
		errno = ENOTSUP;
		return -1;
	}
	scratch = fy_sprintfa("%.*s/tmp", (int)(slash - view->execution), view->execution);
	ctx->cfg->view.project = view->execution;
	ctx->cfg->view.scratch = scratch;
	rc = fyai_shell_sandbox_build(ctx, &sb, &configured);
	ctx->cfg->view.project = previous_project;
	ctx->cfg->view.scratch = previous_scratch;
	if (rc)
		return -1;
	if (configured)
		policy = *configured;
	count = policy.deny_n;
	deny = calloc(count + 2, sizeof(*deny));
	if (!deny) {
		rc = -1;
		goto out;
	}
	for (i = 0; i < count; i++)
		deny[i] = policy.deny[i];
	deny[count++] = view->project;
	if (view->arena)
		deny[count++] = view->arena;
	policy.project_root = view->execution;
	policy.scratch_root = scratch;
	policy.deny = deny;
	policy.deny_n = policy.deny_global_n = count;
	policy.strict = true;
	policy.filter_path = true;
	rc = fyai_sandbox_apply(&policy);
	if (!rc)
		ctx->scope->sandbox_applied = true;
out:
	saved = errno;
	free(deny);
	fyai_shell_sandbox_end(&sb);
	errno = saved;
	return rc;
}

/*
 * Tell the model that a call left a process running, and when it ends. A
 * scope of one call ends the process with the call, so it needs no note.
 */
fy_generic fyai_tool_result_note(struct fyai_ctx *ctx, bool agent_call,
				 fy_generic result)
{
	enum fyai_scope_kind scope = ctx->cfg->sandbox_scope_kind;
	struct fy_generic_builder *gb;
	fy_generic note;

	if (!fy_is_string(result) || scope == FYAI_SCOPE_CALL || agent_call)
		return result;
	gb = fyai_ctx_transient_gb(ctx);
	note = fyai_orphan_note(gb, scope == FYAI_SCOPE_SESSION ?
				"They end with this session." :
				"They end with this exchange.");
	if (!fy_is_string(note))
		return result;
	return fy_stringf(gb, "%s\n%s", fy_castp(&result, ""),
			  fy_castp(&note, ""));
}

/*
 * Cancel background work by name. The name must be unique among the waits,
 * the running sub-agents and the open sessions unless @kind says which.
 */
static fy_generic fyai_cancel_tool(struct fyai_ctx *ctx, fy_generic args,
				   bool *okp)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	struct fyai_tool_job *job;
	fy_generic name_v, kind_v;
	const char *name, *kind;
	bool is_wait, is_agent, is_shell, is_monitor, is_question, is_message;
	bool is_source;
	const char *why = NULL;

	*okp = false;
	name_v = fy_get(args, "name", fy_invalid);
	kind_v = fy_get(args, "kind", fy_invalid);
	name = fy_castp(&name_v, "");
	kind = fy_is_string(kind_v) ? fy_castp(&kind_v, "") : "";
	if (!*name)
		return fy_value(gb, "tool error: give the name to cancel");

	job = fyai_agent_job_named(ctx, name);
	is_agent = job && (!*kind || !strcmp(kind, "agent"));
	is_shell = fyai_shell_session_find(ctx, name) &&
		   (!*kind || !strcmp(kind, "shell"));
	is_wait = (!*kind || !strcmp(kind, "wait")) &&
		  fyai_wait_exists(ctx->waitq, name);
	is_monitor = (!*kind || !strcmp(kind, "monitor")) &&
		     fyai_monitor_running(ctx, name);
	is_question = (!*kind || !strcmp(kind, "question")) &&
		      (fyai_asks_exists(ctx->askq, name) ||
		       fyai_agents_parent_ask_pending(ctx, name));
	is_message = (!*kind || !strcmp(kind, "message")) &&
		     fyai_agents_message_pending(ctx, name);
	is_source = (!*kind || !strcmp(kind, "source")) &&
		    fyai_mcp_source_known(ctx->mcp, name);
	if (is_wait + is_agent + is_shell + is_monitor + is_question + is_source +
	    is_message > 1)
		return fy_stringf(gb, "tool error: '%s' names more than one "
				  "thing; say its kind", name);
	if (is_monitor && fyai_monitor_cancel(ctx, name)) {
		*okp = true;
		return fy_stringf(gb, "[monitor '%s' cancelled]", name);
	}
	if (is_agent) {
		fyai_tool_job_cancel(job);
		*okp = true;
		return fy_stringf(gb, "[agent '%s' was asked to stop]", name);
	}
	if (is_shell)
		return fyai_shell_close_tool(ctx,
			fy_mapping(gb, "name", name, "force", true), okp);
	if (is_question && fyai_asks_cancel(ctx->askq, name)) {
		*okp = true;
		return fy_stringf(gb, "[question '%s' cancelled]", name);
	}
	if (is_question && fyai_agents_parent_ask_cancel(ctx, name)) {
		*okp = true;
		return fy_stringf(gb, "[ask_parent '%s' cancelled]", name);
	}
	if (is_message && fyai_agents_message_cancel(ctx, name)) {
		*okp = true;
		return fy_stringf(gb, "[agent_message '%s' receipt cancelled; "
				  "the message may still be queued]", name);
	}
	if (is_wait && fyai_wait_cancel(ctx->waitq, name)) {
		*okp = true;
		return fy_stringf(gb, "[wait '%s' cancelled]", name);
	}
	if (is_source) {
		if (fyai_mcp_source_stop(ctx->mcp, name, &why)) {
			*okp = true;
			return fy_stringf(gb, "[source '%s' stopped]", name);
		}
		return fy_stringf(gb, "tool error: source '%s': %s", name,
				  why ? why : "it could not be stopped");
	}
	/* A daemon of the scope, by its label or its pid, when nothing else has the name. */
	if ((!*kind || !strcmp(kind, "daemon")) && fyai_scope_stop(ctx->scope, name)) {
		*okp = true;
		return fy_stringf(gb, "[daemon '%s' was asked to stop; it is "
				  "ended after %lld ms if it stays]", name,
				  (long long)ctx->cfg->sandbox_grace_ms);
	}
	return fy_stringf(gb, "tool error: nothing named '%s' is running"
			  "%s%s; use list to see what is open", name,
			  *kind ? " as a " : "", kind);
}

int fyai_tool_call_file_effect(struct fyai_ctx *ctx, fy_generic tool_call)
{
	const char *name;
	const struct fyai_tool_def *def;

	tool_call = fyai_tool_call_effective(ctx, tool_call);
	name = fyai_tool_call_name(ctx, tool_call);
	def = fyai_tool_find(name);

	if (def)
		return def->effect;
	/* An MCP server can do anything. */
	return fyai_mcp_tool_name(name) ? FYAI_TOOL_EFFECT_PROCESS :
					  FYAI_TOOL_EFFECT_NONE;
}

/* A call of the parent that returns at once and starts work for later. */
bool fyai_tool_call_instant(struct fyai_ctx *ctx, fy_generic tool_call)
{
	const struct fyai_tool_def *def;

	tool_call = fyai_tool_call_effective(ctx, tool_call);
	def = fyai_tool_find(fyai_tool_call_name(ctx, tool_call));

	if (!def || !(def->flags & FYAI_TOOL_INSTANT))
		return false;
	if (def->in_parent)
		return def->in_parent(fyai_tool_call_args(ctx, tool_call));
	return def->flags & FYAI_TOOL_PARENT;
}

bool fyai_tool_call_parallel_eligible(struct fyai_ctx *ctx,
				      fy_generic tool_call)
{
	const char *name;
	const struct fyai_tool_def *def;

	tool_call = fyai_tool_call_effective(ctx, tool_call);
	name = fyai_tool_call_name(ctx, tool_call);
	def = fyai_tool_find(name);

	/* The group runs them on the loop of the parent. */
	if (fyai_mcp_tool_name(name) ||
	    (name && (!strcmp(name, "mcp_resource") ||
		      !strcmp(name, "decide"))))
		return false;
	if (def && def->waits &&
	    def->waits(ctx, fyai_tool_call_args(ctx, tool_call)))
		return false;
	if (!def)
		return true;
	/* The group runs it in order, so a wait of the response sees it. */
	if (fyai_tool_call_instant(ctx, tool_call))
		return true;
	if (def->flags & FYAI_TOOL_PARENT)
		return false;
	return !def->in_parent ||
	       !def->in_parent(fyai_tool_call_args(ctx, tool_call));
}

/*
 * Clear live parent-owned state after fork. The objects that a component
 * made are released first, as they close texts of the model and a consumer of
 * the parent would send that on its connection. Then each component forgets
 * what describes the parent, in reverse dependency order: the ones that stand
 * on others go first.
 */
void fyai_ctx_fork_disown(struct fyai_ctx *ctx)
{
	if (!ctx)
		return;
	fyai_uimodel_abandon(ctx);		/* the renderers of the parent */
	fyai_shell_sessions_abandon(ctx);	/* named shells of the parent */
	fyai_tool_jobs_abandon(ctx);		/* its running tool children */
	fyai_waitq_abandon(ctx->waitq);		/* its named waits and their events */
	fyai_asks_abandon(ctx->askq);			/* and its pending questions */
	fyai_fleet_watch_abandon(ctx->fleet);	/* fleet member watchers */
	fyai_ask_abandon(ctx);			/* the questions the parent put */
	fyai_uilog_release(ctx);		/* the span of its command */
	fyai_uiwork_release(ctx);		/* the bands of the parent */
	fyai_uitranscript_release(ctx);		/* the document of the parent */
	fyai_waiters_abandon(ctx);		/* and the waits that hold a call */
	fyai_agent_background_abandon(ctx);	/* its background sub-agents */
	fyai_monitor_abandon(ctx);		/* and its monitors */
	fyai_request_cache_release(ctx);	/* its conversation text */
	fyai_patch_display_clear(ctx);		/* patches it resolved */
	fyai_output_cleanup(ctx);		/* the document it has open */
	fyai_diag_reset(fyai_ctx_diag(ctx));	/* what the parent has not drained yet */
	fyai_session_btw_abandon(ctx);		/* its side questions */
	fyai_skill_dirs_abandon(ctx);		/* the skills it wrote out */
	fyai_settings_abandon(ctx);		/* and the exports */
	fyai_diag_trace_tap(fyai_ctx_diag(ctx),
			NULL, NULL);	/* the recording of the parent */

	fyai_turnstate_abandon(ctx->turn);
	fyai_out_abandon(ctx->out);
	fyai_uistores_abandon(ctx->uistores);
	fyai_screen_abandon(ctx->screen);
	fyai_jobs_abandon(ctx->jobs);
	fyai_agent_state_abandon(ctx->astate);
	fyai_mcp_state_abandon(ctx->mcp);
	fyai_usage_abandon(ctx->usage);
	fyai_branch_state_abandon(ctx->bstate);
	fyai_link_abandon(ctx->link);
	fyai_cred_abandon(ctx->cred);		/* the refresh of the parent */
	fyai_transport_state_abandon(ctx->transport);
	fyai_tty_abandon(ctx->tty);
	fyai_scope_abandon(ctx->scope);
	fyai_loop_reset_interrupt(ctx->loop);
	/* The child owns neither the loop nor the dump of its parent. */
	fyai_loop_abandon(ctx->loop);
	(void)fyai_loop_claim_signals(ctx->loop);
	ctx->acp_rpc = NULL;			/* its connection to a client */
}

/*
 * Whether a sub-agent runs in a view of its own: the call decides, else the
 * agent/isolation setting does.
 */
/* The sub-agents that this agent started: the live ones, then the ones that ended. */
static fy_generic fyai_list_agents(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	struct fyai_tool_job *job;
	fy_generic rows, branch, entry, views;
	const char *nm, *rest;
	char prefix[FYAI_BRANCH_NAME_MAX + sizeof(FYAI_BRANCH_AGENT_PREFIX) + 1];
	size_t len;

	rows = fy_sequence(gb);
	len = snprintf(prefix, sizeof(prefix), "%s/" FYAI_BRANCH_AGENT_PREFIX, fyai_ctx_branch(ctx));
	views = fyai_view_list(ctx, gb);
	for (job = ctx->jobs->tools; job; job = job->next) {
		if (!job->agent || job->btw || job->phase == FYAI_JOB_DONE ||
		    !job->branch || strncmp(job->branch, prefix, len) ||
		    strchr(job->branch + len, '/'))
			continue;
		rest = job->branch + len;
		rows = fy_append(gb, rows, fy_mapping(gb, "name", rest,
			"state", job->terminating ? "stopping" : job->wants_input ? "waiting" : "running",
			"view", fy_is_mapping(fy_get(views, fy_sprintfa(FYAI_VIEW_AGENT_PREFIX "%s", rest),
						     fy_invalid))));
	}
	/* The branch table is what the ended ones left. */
	if (fyai_branches_refresh(ctx) || !fy_is_mapping(ctx->bstate->branches))
		return rows;
	fy_foreach_key_value(branch, entry, ctx->bstate->branches) {
		nm = fy_castp(&branch, "");
		if (strncmp(nm, prefix, len) || !nm[len] || strchr(nm + len, '/') ||
		    !strncmp(nm + len, "btw-", 4) || fyai_agent_job_named(ctx, nm))
			continue;
		rest = nm + len;
		rows = fy_append(gb, rows, fy_mapping(gb, "name", rest, "state", "finished",
			"view", fy_is_mapping(fy_get(views, fy_sprintfa(FYAI_VIEW_AGENT_PREFIX "%s", rest),
						     fy_invalid))));
	}
	return rows;
}

/* The agent views that this agent has: a sub-agent leaves one when it ran isolated. */
static fy_generic fyai_list_views(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	fy_generic rows, view, views;
	const char *key;
	size_t prefix = sizeof(FYAI_VIEW_AGENT_PREFIX) - 1;

	rows = fy_sequence(gb);
	views = fyai_view_list(ctx, gb);
	fy_foreach_key_value(key, view, views) {
		if (strncmp(key, FYAI_VIEW_AGENT_PREFIX, prefix))
			continue;
		rows = fy_append(gb, rows, fy_mapping(gb, "name", fy_value(gb, key + prefix),
						      "state", fy_get(view, "state", "ready")));
	}
	return rows;
}

/* The named terminal sessions of this run that still have a program. */
static fy_generic fyai_list_shells(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	struct fyai_shell_session *sess;
	fy_generic rows;

	rows = fy_sequence(gb);
	for (sess = ctx->jobs->sessions; sess; sess = sess->next) {
		if (sess->exited)
			continue;
		rows = fy_append(gb, rows, fy_mapping(gb, "name", sess->name,
			"command", sess->command ? sess->command : "",
			"state", sess->stop != FYAI_SESSION_STOP_NONE ?
				"stopping" : sess->wants_input ?
				"waiting" : "running"));
	}
	return rows;
}

/*
 * The list tool: what this agent owns and can name in another call. It is the one
 * way to enumerate; each row is scoped to the caller. A name that a row gives is
 * relative to the caller, and a branch, a user view or the object of another
 * agent is not a row.
 */
static fy_generic fyai_list_tool(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	const char *kind = fy_get(args, "kind", "");
	fy_generic result = fy_map_empty;
	bool all = !*kind;

	*okp = false;
	if (!all && !fy_any_equal(kind, "agents", "views", "shells", "waits",
				  "monitors", "daemons", "questions", "messages",
				  "sources"))
		return fy_value(gb, "tool error: kind is agents, views, shells, "
				"waits, monitors, daemons, questions, messages "
				"or sources");
	if (all || !strcmp(kind, "agents"))
		result = fy_assoc(gb, result, "agents", fyai_list_agents(ctx, gb));
	if (all || !strcmp(kind, "views"))
		result = fy_assoc(gb, result, "views", fyai_list_views(ctx, gb));
	if (all || !strcmp(kind, "shells"))
		result = fy_assoc(gb, result, "shells", fyai_list_shells(ctx, gb));
	if (all || !strcmp(kind, "waits"))
		result = fy_assoc(gb, result, "waits", fyai_waits_rows(ctx->waitq, gb));
	if (all || !strcmp(kind, "monitors"))
		result = fy_assoc(gb, result, "monitors",
				  fyai_monitors_rows(ctx, gb));
	if (all || !strcmp(kind, "daemons"))
		result = fy_assoc(gb, result, "daemons",
				  fyai_scope_rows(ctx->scope, gb));
	if (all || !strcmp(kind, "questions"))
		result = fy_assoc(gb, result, "questions",
				  fy_concat(gb, fyai_asks_rows(ctx->askq, gb),
					fyai_agents_parent_ask_rows(ctx, gb)));
	if (all || !strcmp(kind, "messages"))
		result = fy_assoc(gb, result, "messages",
				  fyai_agents_message_rows(ctx, gb));
	if (all || !strcmp(kind, "sources"))
		result = fy_assoc(gb, result, "sources",
				  fyai_mcp_sources_rows(ctx->mcp, gb));
	*okp = true;
	return fy_gb_internalize(gb, result);
}

/*
 * The project_view tool: list a change of the view of a sub-agent that this agent
 * started, or apply it. The name is the one the agent gave the sub-agent. A
 * user view, a reference and the views of other agents are not reachable: each
 * agent has its own store, and the namespace of the sub-agents is the only one
 * the tool names.
 */
static fy_generic fyai_view_tool(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	enum fyai_view_pull_mode mode;
	fy_generic paths = fy_get(args, "paths", fy_seq_empty), result;
	const char *action = fy_get(args, "action", ""), *name = fy_get(args, "name", "");
	const char **selected = NULL, *path;
	size_t count = fy_len(paths), index = 0;
	char *diag;
	int rc;

	*okp = false;
	if (ctx->cfg->view.project)
		return fy_value(ctx->transient->gb, "tool error: project_view is not available inside a view");
	/* The tool is not given to such an agent: refuse a call that names it anyway. */
	if (ctx->cfg->agent_child && !ctx->astate->execution)
		return fy_value(ctx->transient->gb, "tool error: project_view is not available to this agent");
	if (strcmp(action, "changes") && strcmp(action, "diff") && strcmp(action, "apply"))
		return fy_value(ctx->transient->gb, "tool error: action is changes, diff or apply");
	if (fy_is_valid(fy_get(args, "to", fy_invalid)))
		return fy_value(ctx->transient->gb, "tool error: project_view applies changes only to the project");
	if (!*name)
		return fy_value(ctx->transient->gb, "tool error: name the sub-agent");
	selected = calloc(count + 1, sizeof(*selected));
	fyai_error_check(ctx, selected, err, "could not allocate the path list");
	fy_foreach(path, paths)
		selected[index++] = path;
	mode = !strcmp(action, "changes") ? FYAI_VIEW_PULL_CHANGES :
	       !strcmp(action, "diff") ? (fy_get(args, "stat", false) ? FYAI_VIEW_PULL_STAT :
					  FYAI_VIEW_PULL_DIFF) :
	       fy_get(args, "dry_run", false) ? FYAI_VIEW_PULL_DRY_RUN : FYAI_VIEW_PULL_APPLY;
	rc = fyai_view_pull_agent(ctx, ctx->transient->gb, name, selected, count,
				  mode, &result);
	free(selected);
	if (rc) {
		diag = fyai_diag_string(fyai_ctx_diag(ctx));
		result = fy_gb_internalize(ctx->transient->gb,
			fy_stringf("tool error: %s", diag && *diag ? diag : "the view could not be read"));
		free(diag);
		return result;
	}
	/* A conflict is an outcome to read, not a failure of the call. */
	ctx->cfg->exit_status = 0;
	*okp = true;
	return fy_gb_internalize(ctx->transient->gb, result);
err:
	return fy_value(ctx->transient->gb, "tool error: out of memory");
}

int fyai_run_tool_verb(struct fyai_ctx *ctx)
{
	struct fyai_tool_args *a = &ctx->cfg->cmd.args.tool;
	bool ok;
	fy_generic args, result;
	char *stdin_buf = NULL;
	const char *args_text;
	int rc, ret = -1;

	/* Before the transient builder exists, so there is no out: to jump to. */
	if (!a->name || !*a->name) {
		fyai_error(ctx, "missing tool name");
		return -1;
	}

	if (fyai_setup_transient_builder(ctx))
		return -1;

	/* Arguments: from argv, else stdin, else an empty object. */
	args_text = a->args_json;
	if (!args_text) {
		stdin_buf = read_all_stdin();
		args_text = stdin_buf;
	}
	if (!args_text || !*args_text)
		args_text = "{}";

	args = fyut_parse_json_string(ctx->transient->gb, args_text);
	fyai_error_check(ctx, fy_is_valid(args), out,
			 "invalid JSON arguments");

	/*
	 * Sanitize the environment and confine this process before running the
	 * tool: the one-shot process *is* the sandboxed context, so no fork is
	 * needed. The shell tool still forks internally to capture output and
	 * inherits this confinement.
	 */
	rc = fyai_env_sanitize_policy(ctx, NULL);
	fyai_error_check(ctx, !rc, out,
			 "tool: could not remove every credential from the environment");
	rc = fyai_tool_apply_sandbox(ctx);
	fyai_error_check(ctx, !rc, out,
			 "tool: could not apply sandbox policy");

	result = fyai_tool_run_one(ctx, a->name, args, &ok);
	result = fy_gb_internalize(ctx->transient->gb, result);

	if (fy_is_string(result))
		/* Machine output: the verb result as it stands. */
		(void)fyai_sink_printf(ctx->out->sink, FYAI_SINK_MACHINE, "%s\n",
				       fy_castp(&result, ""));
	else
		emit_generic_to_sink(ctx, NULL, result, ctx->cfg->pretty);
	ret = 0;
out:
	free(stdin_buf);
	fyai_cleanup_transient_builder(ctx);
	return ret;
}
