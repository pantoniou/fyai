/*
 * fyai_cmd_session.c - handlers of the commands that only a session has
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * These act on the live session: its tiles, its pickers, and its side
 * questions. The backends present what they do.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_buf.h"
#include "fyai_fleet_ops.h"
#include "fyai_config.h"
#include "fyai_fleet_watch.h"
#include "fyai_pending.h"
#include "fyai_remote.h"
#include "fyai_turn.h"
#include "fyai_uimodel.h"
#include "fyai_host.h"
#include "fyai.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_agents.h"
#include "fyai_branch.h"
#include "fyai_browser.h"
#include "fyai_sink.h"
#include "fyai_session.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "fyai_todo.h"
#include "fyai_transport_boot.h"
#include "fyai_ui.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_SESSION

/* The dispatcher ends the session before a handler runs. */
int fyai_cmd_exit(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_ui_quit_request(fyai_cmd_call_ctx(call));
	return 0;
}

int fyai_cmd_reload(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	char *branch;
	int rc;

	(void)result;
	fyai_error_check(ctx, !ctx->cfg->transient, err,
			 "reload: transient state cannot survive a restart");
	fyai_error_check(ctx, !ctx->cfg->root_pinned, err,
			 "reload: a pinned root cannot be republished");
	fyai_error_check(ctx, ctx->arena->durable_allocator && ctx->arena->durable_gb, err,
			 "reload: no arena is open to retain the session");
	fyai_error_check(ctx, !fyai_tools_active(ctx), err,
			 "reload: close live shells and sub-agents before restarting");
	fyai_error_check(ctx, !fyai_agents_attached(ctx), err,
			 "reload: close attached agents before restarting");
	fyai_error_check(ctx, !fyai_ui_has_line(ctx), err,
			 "reload: process queued input before restarting");
	fyai_error_check(ctx, fyai_exec_self_available(), err,
			 "reload: executing this binary is not supported here");
	if (!fyai_host_memfd_available())
		fyai_error_check(ctx,
			 !ctx->cfg->api_key_explicit || !ctx->cfg->api_key, err,
			 "reload: this platform cannot pass an explicit API key "
			 "without storing it");
	branch = strdup(fyai_ctx_branch(ctx));
	fyai_error_check(ctx, branch, err,
			 "reload: cannot retain the active branch");
	ctx->cfg->reload_branch = branch;
	rc = fyai_publish_state(ctx);
	if (rc) {
		ctx->cfg->reload_branch = NULL;
		free(branch);
		return -1;
	}
	return 0;
err:
	return -1;
}

int fyai_cmd_btw(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_session_btw(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "question"));
}

int fyai_cmd_branches(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_browser_open(fyai_cmd_call_ctx(call));
}

/*
 * A named session is selected for this invocation; HEAD does not move. With
 * no name, the picker selects: in a session, and before the verb starts its
 * session.
 */
int fyai_cmd_resume(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "session");

	(void)result;
	/* The verb selected its session before setup; the prompt runs it. */
	if (call->surface == FYAI_CMD_CLI)
		return fyai_prompt(fyai_cmd_call_ctx(call));
	if (!name)
		return fyai_browser_open_switch(fyai_cmd_call_ctx(call),
						fyai_cmd_arg_bool(call, "all"));
	return fyai_session_branch_switch(fyai_cmd_call_ctx(call), name, false, true);
}

/* A new `session/` branch that starts empty; the branch left is not changed. */
int fyai_cmd_session_new(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	char name[FYAI_BRANCH_NAME_MAX + 1];
	int rc;

	/* Hand off active work to server; idle sessions reset in place. */
	if (fyai_session_working(ctx))
		return fyai_session_leave(ctx, "");
	rc = fyai_branches_refresh(ctx);
	fyai_error_check(ctx, !rc, err, "session: could not refresh the branches");
	rc = fyai_branch_session_name(ctx->bstate->branches, name, sizeof(name));
	fyai_error_check(ctx, !rc, err, "session: could not name a new session");
	rc = fyai_session_branch_switch(ctx, name, true, true);
	if (rc)
		return -1;
	rc = fyai_session_clear(ctx);
	fyai_error_check(ctx, !rc, err,
			 "session: could not empty the new session '%s'", name);
	*result = fy_mapping(call->gb, "branch", fyai_ctx_branch(ctx));
	return 0;
err:
	return -1;
}

/* Schedule the interactive loop to continue a model turn from current head. */
int fyai_cmd_continue(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	(void)result;
	fyai_error_check(ctx, fyai_turn_continuable(ctx->turn->last_message), err,
			 "continue: the conversation does not end with a tool result "
			 "or a message to answer");
	ctx->turn->continue_requested = true;
	/* Restore any pending work persisted by an interrupted process. */
	(void)fyai_pending_restore(ctx);
	return 0;
err:
	return -1;
}

/* List live sessions currently hosted by this project's server. */
int fyai_cmd_session_list(struct fyai_cmd_call *call, fy_generic *result)
{
	fy_generic live, session, rows = fy_seq_empty;

	live = fyai_remote_live_sessions(fyai_cmd_call_ctx(call), call->gb);
	fy_foreach(session, live)
		rows = fy_append(call->gb, rows, fy_mapping(call->gb,
			"branch", fy_get(session, "branch", ""),
			"state", fyai_remote_live_state(session),
			"attached", fy_get(session, "attached", false),
			"pid", fy_get(session, "pid", 0LL)));
	*result = rows;
	return 0;
}

/* ---- fleet commands (doc/fyai-fleet-sdd.md) ---------------------------- */

int fyai_cmd_fleet_list(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *project = fyai_cmd_arg_str(call, "project");

	if (fyai_fleet_rows_list(fyai_cmd_call_ctx(call), call->gb, result))
		return -1;
	*result = fyai_fleet_rows_in(call->gb, *result, project);
	return 0;
}

/* Terminate live fleet sessions, keeping self when invoked interactively. */
int fyai_cmd_fleet_kill(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *self = NULL;

	if (call->surface == FYAI_CMD_SESSION) {
		self = fyai_fleet_name_full(ctx, call->gb, fyai_ctx_branch(ctx));
		if (!self)
			return -1;
	}
	return fyai_fleet_kill(ctx, call->gb, fyai_cmd_arg_str(call, "project"),
			       fyai_cmd_arg_bool(call, "force"), self, result);
}

/* Get or set the fleet panel visibility setting (on|off). */
int fyai_cmd_fleet_panel(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *value = fyai_cmd_arg_str(call, "value");
	bool on;

	if (value) {
		if (!strcmp(value, "on") || !strcmp(value, "true"))
			on = true;
		else if (!strcmp(value, "off") || !strcmp(value, "false"))
			on = false;
		else {
			fyai_error(ctx, "%s: invalid value '%s' (on|off)",
				   call->path, value);
			return -1;
		}
		if (fyai_fleet_watch_panel_set(ctx, on))
			return -1;
	}
	on = fy_get(fy_get(ctx->cfg->config_doc, "fleet", fy_invalid), "panel",
		    true);
	*result = fy_mapping(call->gb, "setting", "panel",
			     "value", on ? "on" : "off");
	return 0;
}

int fyai_cmd_fleet_scan(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_fleet_rows_scan(fyai_cmd_call_ctx(call), call->gb, result);
}

int fyai_cmd_fleet_tasks(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_fleet_rows_tasks(fyai_cmd_call_ctx(call), call->gb, result);
}

int fyai_cmd_fleet_search(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *query = fyai_cmd_arg_str(call, "query");
	fy_generic keys;
	int rc;

	rc = fyai_fleet_rows_search(fyai_cmd_call_ctx(call), call->gb, query,
				    fy_get(call->args, "limit", 0LL), result);
	if (rc)
		return rc;
	keys = fy_sequence(call->gb, "name", "kind", "where", "text");
	fyai_cmd_found_table(call, keys, query);
	return 0;
}

int fyai_cmd_fleet_read(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_fleet_rows_read(fyai_cmd_call_ctx(call), call->gb,
				    fyai_cmd_arg_str(call, "branch"),
				    fy_get(call->args, "turns", 0LL), result);
}

/* Update a fleet task state (open, done, or dropped) for this root session. */
int fyai_cmd_fleet_task(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *id = fyai_cmd_arg_str(call, "id");
	const char *state = fyai_cmd_arg_str(call, "state");

	if (fyai_fleet_task_mark(fyai_cmd_call_ctx(call), id, state, true))
		return -1;
	*result = fy_mapping(call->gb, "id", id, "state", state);
	return 0;
}

/* Terminate a single live session hosted on the server. */
int fyai_cmd_session_kill(struct fyai_cmd_call *call, fy_generic *result)
{
	bool busy = false;

	if (fyai_fleet_close(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "branch"),
			     fyai_cmd_arg_bool(call, "force"), &busy))
		return -1;
	*result = fy_mapping(call->gb, "branch", fyai_cmd_arg_str(call, "branch"),
			     "busy", busy);
	return 0;
}

/* Dispatch a supervisor control event @subtype to the target session branch. */
static int session_supervise(struct fyai_cmd_call *call, const char *subtype,
			     fy_generic fields, fy_generic *result)
{
	if (fyai_fleet_supervise(fyai_cmd_call_ctx(call),
				 fyai_cmd_arg_str(call, "branch"), subtype, fields))
		return -1;
	*result = fy_mapping(call->gb, "branch", fyai_cmd_arg_str(call, "branch"));
	return 0;
}

int fyai_cmd_session_send(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *from = fyai_cmd_arg_str(call, "from");
	bool wait = fyai_cmd_arg_bool(call, "wait");
	int rc;

	rc = session_supervise(call, "fyai_session_send", fy_mapping(call->gb,
		"text", fyai_cmd_arg_str(call, "text"),
		"from", from ? from : "user", "wait", wait), result);
	if (!rc)
		*result = fy_assoc(call->gb, *result, "accepted", true,
				   "published", wait, "queued", (bool)!wait);
	return rc;
}

int fyai_cmd_session_halt(struct fyai_cmd_call *call, fy_generic *result)
{
	return session_supervise(call, "fyai_session_interrupt", fy_map_empty,
				 result);
}

int fyai_cmd_session_answer(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *request = fyai_cmd_arg_str(call, "request");
	fy_generic fields = fy_mapping(call->gb,
		"answer", fyai_cmd_arg_str(call, "answer"));

	if (request)
		fields = fy_assoc(call->gb, fields, "request", request);
	return session_supervise(call, "fyai_session_answer", fields, result);
}

/* Adopt a live user-started session into this root session's fleet. */
int fyai_cmd_session_adopt(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "name"), *text;
	long long id = 0;

	text = fyai_cmd_arg_str(call, "text");
	if (fyai_fleet_adopt(ctx, call->gb, name, text, true, &id))
		return -1;
	*result = fy_mapping(call->gb, "name", fyai_fleet_name_full(ctx, call->gb,
								     name),
			     "task", id);
	return 0;
}

/*
 * Launch fyai with @args in a work-pane split tile titled @title. Runs
 * unsandboxed because the shell sandbox blocks access to the server socket.
 * Propagates the current terminal theme variant via FYAI_TERMINAL_VARIANT.
 */
static int fleet_tile(struct fyai_cmd_call *call, const char *cmd,
		      const char *args, const char *title)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_buf line = { 0 };
	char exe[PATH_MAX];
	ssize_t n;
	int rc = -1;

	n = fyai_host_executable(exe, sizeof(exe) - 1);
	fyai_error_check(ctx, n > 0, out,
			 "%s: cannot find the program of fyai", cmd);
	exe[n] = '\0';
	/* Pass theme variant so the nested client skips terminal probing. */
	rc = fyai_buf_append(&line, ctx->cfg->theme_variant &&
			     !strcmp(ctx->cfg->theme_variant, "light") ?
			     "FYAI_TERMINAL_VARIANT=light " :
			     "FYAI_TERMINAL_VARIANT=dark ") ||
	     fyai_shell_quote(&line, exe) ||
	     fyai_buf_append(&line, " ") || fyai_buf_append(&line, args);
	fyai_error_check(ctx, !rc, out, "%s: cannot make the command", cmd);
	rc = fyai_tools_split(ctx, line.data, title);
	fyai_error_check(ctx, !rc, out, "%s: the tile could not start", cmd);
out:
	free(line.data);
	return rc ? -1 : 0;
}

/* Open a work-pane split tile running `fleet attach` for session @name. */
static int fleet_tile_attach(struct fyai_cmd_call *call, const char *cmd,
			     const char *name, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_buf args = { 0 };
	const char *full;
	int rc = -1;

	/* Split-worker mode is required so a server exists to attach to. */
	fyai_error_check(ctx, ctx->turn->background, out,
			 "%s: this session does not run at a worker; a session "
			 "on a terminal does", cmd);
	full = fyai_fleet_jump_name(ctx, call->gb, name);
	if (!full)
		return -1;
	rc = fyai_buf_append(&args, "fleet attach ") ||
	     fyai_shell_quote(&args, full);
	fyai_error_check(ctx, !rc, out, "%s: cannot make the command", cmd);
	rc = fleet_tile(call, cmd, args.data,
			fy_sprintfa("split %s", full));
	if (!rc)
		*result = fy_mapping(call->gb, "name", full);
out:
	free(args.data);
	return rc ? -1 : 0;
}

/*
 * Jump to a fleet session (doc/fyai-fleet-sdd.md, section 11). Backgrounds
 * this session on its server and attaches the terminal to the target with a
 * return target for `/root`. With `split`, attaches in a work-pane tile.
 */
int fyai_cmd_fleet_jump(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name, *self;

	if (fyai_cmd_arg_bool(call, "split"))
		return fleet_tile_attach(call, "jump",
					 fyai_cmd_arg_str(call, "name"), result);
	name = fyai_fleet_jump_name(ctx, call->gb,
				    fyai_cmd_arg_str(call, "name"));
	self = name ? fyai_fleet_name_full(ctx, call->gb, fyai_ctx_branch(ctx)) : NULL;
	if (!name || !self)
		return -1;
	fyai_error_check(ctx, strcmp(name, self), err,
			 "jump: '%s' is this session", name);
	if (fyai_session_leave(ctx, fy_gb_intern_string(call->gb,
			fy_sprintfa("jump:%s %s", name, self))))
		return -1;
	*result = fy_mapping(call->gb, "name", name, "back", self);
	return 0;
err:
	return -1;
}

/*
 * Open a split work-pane tile. With `name`, attach to that fleet session.
 * Without `name`, launch a second full session on the current branch with
 * `branch/on_conflict=fork` so concurrent commits automatically diverge to a
 * forked branch.
 */
int fyai_cmd_tile_split(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "name");
	struct fyai_buf args = { 0 };
	int rc = -1;

	if (name)
		return fleet_tile_attach(call, "split", name, result);
	fyai_error_check(ctx, !ctx->bstate->session_unstored ||
			 strcmp(ctx->bstate->session_unstored,
				fyai_ctx_branch(ctx)),
			 out, "split: this session has no exchange yet, so there "
			 "is nothing to share");
	rc = fyai_config_session_set(ctx, "branch/on_conflict",
				     fy_value(call->gb, "fork"));
	if (rc)
		return -1;
	rc = fyai_buf_append(&args, "--set branch/on_conflict=fork -b ") ||
	     fyai_shell_quote(&args, fyai_ctx_branch(ctx));
	fyai_error_check(ctx, !rc, out, "split: cannot make the command");
	rc = fleet_tile(call, "split", args.data,
			fy_sprintfa("split %s", fyai_ctx_branch(ctx)));
	if (!rc)
		*result = fy_mapping(call->gb, "name", fyai_ctx_branch(ctx));
out:
	free(args.data);
	return rc ? -1 : 0;
}

/* Return from a `/jump` session to the originating root session. */
int fyai_cmd_fleet_root(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	return fyai_session_leave(fyai_cmd_call_ctx(call), "root:");
}

/* Schedule exec into a fleet session client after this command exits. */
int fyai_cmd_fleet_attach(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	bool watch = false;

	if (fyai_fleet_attach(fyai_cmd_call_ctx(call), name,
			      fyai_cmd_arg_str(call, "return"), &watch))
		return -1;
	*result = fy_mapping(call->gb, "name", name, "watch", watch);
	return 0;
}

/* Start a new fleet session in a project with an initial task. */
int fyai_cmd_fleet_start(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_fleet_start(fyai_cmd_call_ctx(call), call->gb,
				fyai_cmd_arg_str(call, "project"),
				fyai_cmd_arg_str(call, "task"),
				fyai_cmd_arg_str(call, "branch"), true, result);
}

/* Create a project under the fleet root and optionally start a session. */
int fyai_cmd_fleet_create(struct fyai_cmd_call *call, fy_generic *result)
{
	bool kept;
	int rc;

	rc = fyai_fleet_create(fyai_cmd_call_ctx(call), call->gb,
			       fyai_cmd_arg_str(call, "project"),
			       fyai_cmd_arg_str(call, "task"),
			       fyai_cmd_arg_str(call, "branch"),
			       fyai_cmd_arg_bool(call, "default_config"), true,
			       result);
	if (!rc) {
		kept = !fy_get(*result, "created", false);
		*result = fy_assoc(call->gb, *result, "kept", kept);
	}
	return rc;
}

/*
 * Hand off this split-worker session (including any in-flight turn) to the
 * project server and detach the terminal client.
 */
int fyai_cmd_background(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);

	fyai_error_check(ctx, ctx->turn->background, err,
			 "background: this session does not run at a worker; a session "
			 "on a terminal does");
	fyai_error_check(ctx, !ctx->cfg->transient && !ctx->cfg->root_pinned, err,
			 "background: a server cannot read a transient or pinned session");
	fyai_error_check(ctx, !ctx->bstate->session_unstored, err,
			 "background: the session has no stored exchange yet");
	if (ctx->turn->background(ctx, ctx->turn->background_data))
		return -1;
	(void)result;
	return 0;
err:
	return -1;
}

int fyai_cmd_zoom(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	const char *what;

	if (name && !strcmp(name, "off")) {
		/* fyai_tools_unzoom() reports the focus change. */
		fyai_tools_unzoom(fyai_cmd_call_ctx(call));
		return 0;
	}
	what = fyai_tools_zoom(fyai_cmd_call_ctx(call), name);
	*result = what ? fy_mapping(call->gb, "zoomed", what) :
		  fy_mapping(call->gb, "unknown", (bool)name,
			     "idle", !name);
	return 0;
}

int fyai_cmd_sessions(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fyai_tools_sessions_data(fyai_cmd_call_ctx(call), call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "sessions: cannot list the sessions");
	return 0;
err:
	return -1;
}

/* The lines of what `kill --all` stopped, one for each, or a note for none. */
static fy_generic kill_report(struct fy_generic_builder *gb, fy_generic stopped)
{
	fy_generic row, report = fy_value(gb, "");
	const char *sep = "";

	fy_foreach(row, stopped) {
		report = fy_stringf(gb, "%s%s%s %s", fy_castp(&report, ""),
				    sep, fy_get(row, "action", ""),
				    fy_get(row, "name", ""));
		sep = "\n";
	}
	return fy_len(stopped) ? report : fy_value(gb, "nothing to stop");
}

int fyai_cmd_kill(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "name");
	bool all = fyai_cmd_arg_bool(call, "all");
	const char *action = NULL;
	fy_generic stopped;
	int rc;

	fyai_error_check(ctx, !all || fy_str_empty(name), err,
			 "kill: give a name or --all, not both");
	if (all) {
		stopped = fyai_tools_kill_all(ctx, call->gb);
		*result = fy_mapping(call->gb, "stopped", stopped,
				     "report", kill_report(call->gb, stopped));
		return 0;
	}
	rc = fyai_tools_kill(ctx, name, &action);
	if (rc)
		goto err;
	*result = fy_mapping(call->gb, "name", name, "action", action);
	return 0;
err:
	return -1;
}

/* One table shows the sections of the status: `Auth / status`, ... */
static fy_generic status_flatten(struct fy_generic_builder *gb,
				 fy_generic data)
{
	fy_generic out, key, value, k2, v2;
	const char *prefix, *name;

	out = fy_map_empty;
	fy_foreach_key_value(key, value, data) {
		if (!fy_is_mapping(value)) {
			out = fy_assoc(gb, out, key, value);
			continue;
		}
		prefix = fy_equal(key, "auth") ? "Auth" : "Usage";
		fy_foreach_key_value(k2, v2, value) {
			if (fy_is_mapping(v2) || fy_is_sequence(v2))
				continue;
			name = fy_sprintfa("%s / %s", prefix,
					   fy_castp(&k2, ""));
			out = fy_assoc(gb, out, name, v2);
		}
	}
	return out;
}

/*
 * The sub-agent that @name designates: a transport execution number, or a
 * name or branch of a live sub-agent of this process. 0 when there is none.
 */
static uint64_t profiles_agent(struct fyai_ctx *ctx, const char *name)
{
	char *end;
	unsigned long long n;

	n = strtoull(name, &end, 10);
	if (*name && !*end)
		return n;
	return fyai_tool_agent_transport_exec(ctx, name);
}

int fyai_cmd_profiles(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *agent = fyai_cmd_arg_str(call, "agent");
	uint64_t id = 0;
	fy_generic reply;

	if (!fyai_cmd_call_ctx(call)->transport->client) {
		fyai_error(fyai_cmd_call_ctx(call), "profiles: credential isolation is not "
			   "active in this run");
		return -1;
	}
	if (!fy_str_empty(agent)) {
		id = profiles_agent(fyai_cmd_call_ctx(call), agent);
		if (!id) {
			fyai_error(fyai_cmd_call_ctx(call), "profiles: no running sub-agent '%s'",
				   agent);
			return -1;
		}
	}
	if (fyai_transport_describe((fyai_cmd_call_ctx(call))->transport, call->gb, id, &reply))
		return -1;
	*result = fy_get(reply, "profiles", fy_seq_empty);
	return 0;
}

int fyai_cmd_status(struct fyai_cmd_call *call, fy_generic *result)
{
	fy_generic data;

	data = fyai_session_status_data(fyai_cmd_call_ctx(call), call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(data), err,
			 "status: cannot build the report");
	*result = call->format == FYAI_CMD_OUT_MARKDOWN ?
		  status_flatten(call->gb, data) : data;
	return 0;
err:
	return -1;
}

int fyai_cmd_todo_show(struct fyai_cmd_call *call, fy_generic *result)
{
	*result = fyai_todo_rows(fyai_cmd_call_ctx(call), call->gb);
	fyai_error_check(fyai_cmd_call_ctx(call), fy_is_valid(*result), err,
			 "todo: cannot build the todo list");
	return 0;
err:
	return -1;
}

int fyai_cmd_todo_clear(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	if (fyai_todo_clear(fyai_cmd_call_ctx(call)))
		return -1;
	*result = fy_mapping(call->gb, "cleared", true);
	return 0;
}
