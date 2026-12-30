/*
 * fyai_agent_view.c - sub-agent titles and views, and inline terminals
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
#include "fyai_settings.h"
#include "fyai_todo.h"
#include "fyai_home.h"
#include "fyai_tools.h"
#include "fyai_tools_int.h"
#include "fyai_orphan.h"
#include "fyai_view.h"
#include "fyai_cover.h"
#include "fyai_fsview.h"
#include "fyai_asks.h"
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


static char *agent_title_with_bar(struct fyai_tool_job *job, char *title,
				  bool say);

void fyai_tools_inline_refence(struct fyai_ctx *ctx)
{
	struct fyai_shell_session *sess;
	int sep;

	if (!ctx)
		return;
	sep = fyai_inline_sep(ctx);
	for (sess = ctx->jobs->sessions; sess; sess = sess->next)
		if (sess->inline_block && sess->inline_sep != sep)
			fyai_shell_session_inline_paint(sess, false);
}

/* Publish what every live tile has drawn since the last frame. */
void fyai_tool_surfaces_publish(struct fyai_ctx *ctx)
{
	struct fyai_shell_session *sess;

	if (!ctx)
		return;
	for (sess = ctx->jobs->sessions; sess; sess = sess->next) {
		if (sess->inline_block) {
			fyai_shell_session_inline_follow(sess);
			if (fyai_terminal_view_dirty(sess->view))
				fyai_shell_session_inline_paint(sess, false);
			continue;
		}
		if (sess->surface && fyai_tile_draws_program(sess->present) &&
		    fyai_ui_surface_publish(sess->surface, sess->view) > 0)
			fyai_ui_wake(ctx);
	}
}

bool fyai_tool_surfaces_active(const struct fyai_ctx *ctx)
{
	const struct fyai_shell_session *sess;

	if (!ctx)
		return false;
	for (sess = ctx->jobs->sessions; sess; sess = sess->next)
		if (sess->surface)
			return true;
	return false;
}

/*
 * Build the title of a sub-agent tile: the call title, then the branch leaf,
 * the model, and the execution id from the agent registry. Leave out a field
 * that the registry does not have. The caller frees the result.
 */
static char *agent_title_with_bar(struct fyai_tool_job *job, char *title,
				  bool say);

char *fyai_agent_head_title_ui(struct fyai_tool_job *job)
{
	return agent_title_with_bar(job, fyai_agent_head_title(job), true);
}

char *fyai_agent_head_title(struct fyai_tool_job *job)
{
	const char *base, *end, *leaf, *model, *id;
	const char *leaf_part, *model_part, *text;
	long long execution, started;
	fy_generic call_args, call_name;
	char *title;

	base = job->title ? job->title : "**agent**";
	while (*base == '\n' || *base == '\r' ||
	       *base == ' ' || *base == '\t')
		base++;
	end = base + strlen(base);
	while (end > base && (end[-1] == '\n' || end[-1] == '\r'))
		end--;
	(void)fyai_agents_branch_identity(fyai_tool_job_ctx(job), job->branch, &model,
					  &execution, &started);
	leaf = job->branch ? strstr(job->branch, FYAI_BRANCH_AGENT_PREFIX) : NULL;
	leaf = leaf ? leaf + sizeof(FYAI_BRANCH_AGENT_PREFIX) - 1 : job->branch;
	/* The call title already names the agent. */
	if (!fy_str_empty(leaf) && job->agent && fy_is_valid(job->call)) {
		call_args = fyai_tool_call_args(fyai_tool_job_ctx(job), job->call);
		call_name = fy_get(call_args, "name");
		if (fy_equal(call_name, leaf))
			leaf = NULL;
	}
	id = execution > 0 ? fy_sprintfa(" #%lld", execution) : "";
	leaf_part = fy_str_empty(leaf) ? "" : fy_sprintfa(" `%s`", leaf);
	model_part = fy_str_empty(model) ? "" : fy_sprintfa(" `%s`", model);
	text = fy_sprintfa("%.*s%s%s%s\n", (int)(end - base), base,
			   leaf_part, model_part, id);
	title = strdup(text);
	fyai_error_check(fyai_tool_job_ctx(job), title, err_out,
			 "cannot format the tile title of agent %s",
			 job->branch ? job->branch : "");
	return title;

err_out:
	return NULL;
}

/* Paint the title of a live sub-agent tile with the running mark. */
/*
 * Put the meter bar of the progress that the agent reports after its
 * description, and with @say the state and message it reports. Takes @title
 * and returns the new one; @title stays when the agent reports nothing.
 */
static char *agent_title_with_bar(struct fyai_tool_job *job, char *title,
				  bool say)
{
	struct fyai_ctx *ctx = fyai_tool_job_ctx(job);
	struct fyai_buf b = {0};
	char pct[16], said[160];
	char *out, *lit;
	int p = fyai_agents_branch_progress(ctx, job->branch);
	size_t len;
	int rc = 0;

	if (!say || !fyai_agents_branch_pstatus_text(ctx, job->branch, said,
						     sizeof(said)))
		said[0] = '\0';
	if ((p < 0 && !said[0]) || !title)
		return title;
	len = strlen(title);
	while (len && (title[len - 1] == '\n' || title[len - 1] == '\r'))
		len--;
	rc = fyai_buf_append_data(&b, title, len);
	if (!rc && p >= 0) {
		snprintf(pct, sizeof(pct), " %d%%", p);
		rc = fyai_buf_append(&b, " ") ||
		     markdown_progress_bar_ui(ctx->cfg, p, &b) ||
		     fyai_buf_append(&b, pct);
	}
	if (!rc && said[0]) {
		/* The text is the model's: no markup of it is acted on. */
		lit = fyai_prompt_literal(said);
		/* Italic, in brackets; the brackets are escaped so that they
		 * are never read as a link. */
		rc = !lit || fyai_buf_append(&b, "  *\\[") ||
		     fyai_buf_append(&b, lit) || fyai_buf_append(&b, "\\]*");
		free(lit);
	}
	if (rc || fyai_buf_append(&b, "\n")) {
		free(b.data);
		return title;
	}
	out = b.data;
	free(title);
	return out;
}

/* Whether the queued wait report of the sub-agent on @branch is still live. */
bool fyai_event_agent_live(struct fyai_ctx *ctx, const char *branch)
{
	struct fyai_tool_job *job;

	if (!ctx || fy_str_empty(branch))
		return false;
	for (job = ctx->jobs->tools; job; job = job->next) {
		if (!job->agent || job->phase == FYAI_JOB_DONE || !job->branch)
			continue;
		if (!strcmp(job->branch, branch))
			return true;
	}
	return false;
}

/* Give a running sub-agent the line that the model has for it. */
fy_generic fyai_agent_input_tool(struct fyai_ctx *ctx, fy_generic args,
				 bool *okp)
{
	struct fyai_tool_job *job;
	const char *name, *text;
	fy_generic name_v, input_v;

	*okp = false;
	name_v = fy_get(args, "name", fy_invalid);
	name = fy_castp(&name_v, "");
	job = fyai_agent_job_named(ctx, name);
	if (!job)
		return fy_stringf(ctx->transient->gb,
			"tool error: no sub-agent named '%s' is running; one "
			"that has finished is reached with the agent tool",
			name);
	input_v = fy_get(args, "input", fy_invalid);
	text = fy_castp(&input_v, "");
	if (fyai_agents_input_branch(ctx, job->branch, text))
		return fy_stringf(ctx->transient->gb,
			"tool error: the sub-agent '%s' takes no line now",
			name);
	*okp = true;
	return fy_stringf(ctx->transient->gb,
			  "[agent '%s': the line was sent]", name);
}

/* The sub-agent is done: a client ends its tile as this outcome says. */
void fyai_agent_ended(struct fyai_tool_job *job, bool ok)
{
	job->ended = true;
	job->ended_ok = ok;
	fyai_tools_work_update(fyai_tool_job_ctx(job));
}

bool fyai_agent_isolated(struct fyai_ctx *ctx, fy_generic args)
{
	fy_generic asked = fy_get(args, "isolated", fy_invalid);
	fy_generic section = fy_get(ctx->cfg->config_doc, "agent", fy_invalid);

	/* The view that an agent or a session runs in is shared by what it starts. */
	if (ctx->cfg->view.project)
		return false;
	if (fy_is_bool(asked))
		return fy_cast(asked, false);
	return fy_equal(fy_get(section, "isolation", "none"), "view");
}

/*
 * The view of a sub-agent is named for it in the namespace of the sub-agents. The
 * name is one component of characters that a command takes without quoting, so
 * the name of an agent cannot leave the namespace.
 */
int fyai_agent_view_begin(struct fyai_ctx *ctx, const char *agent,
			  struct fyai_view_run **run)
{
	char name[FYAI_BRANCH_NAME_MAX + 8];
	size_t i, n;
	int rc;

	if (ctx->cfg->view.project) {
		fyai_error(ctx, "a sub-agent that runs in a view cannot isolate "
			   "its own sub-agents");
		return -1;
	}
	n = snprintf(name, sizeof(name), FYAI_VIEW_AGENT_PREFIX);
	for (i = 0; agent[i] && n + 1 < sizeof(name); i++)
		name[n++] = isalnum((unsigned char)agent[i]) || agent[i] == '_' ||
			    agent[i] == '-' ? agent[i] : '-';
	name[n] = '\0';
	rc = fyai_view_run_begin(ctx, name, run);
	return rc;
}

/* Capture what the isolated sub-agent changed and tell its parent where it is. */
void fyai_agent_view_finish(struct fyai_ctx *ctx, struct fyai_tool_job *job,
			    fy_generic *result)
{
	char *summary = NULL;
	const char *name = fyai_view_run_name(job->view_run);
	int rc;

	rc = fyai_view_run_finish(ctx, job->view_run, &summary);
	if (!fy_is_string(*result)) {
		fyai_view_run_free(job->view_run);
		job->view_run = NULL;
		free(summary);
		return;
	}
	if (rc)
		*result = fy_stringf(ctx->transient->gb, "%s\n\n[The sub-agent ran in the view "
				     "'%s', but its changes could not be captured; see the "
				     "diagnostics.]", fy_castp(result, ""), name);
	else
		*result = fy_stringf(ctx->transient->gb, "%s\n\n[The sub-agent ran in the view "
				     "'%s'. Its changes are not in the project; %s\nReview "
				     "them with the project_view tool, as '%s', or `view diff %s`.]",
				     fy_castp(result, ""), name,
				     summary ? summary : "the change could not be listed",
				     name + sizeof(FYAI_VIEW_AGENT_PREFIX) - 1, name);
	free(summary);
	fyai_view_run_free(job->view_run);
	job->view_run = NULL;
}

bool fyai_tools_kept_surface(struct fyai_ctx *ctx,
			     const struct fytim_surface *sf)
{
	struct fyai_shell_session *sess;

	if (!ctx || !sf)
		return false;
	for (sess = ctx->jobs->sessions; sess; sess = sess->next)
		if (sess->surface == sf)
			return sess->exited && sess->keep_tile;
	return false;
}
