/* SPDX-License-Identifier: MIT */
/*
 * The pane of one call of the transcript. A double click on the title of a
 * call runs `fyai -b BRANCH session call CALL` beside the session, in a pane
 * of the terminal host or in a tile (doc/fyai-terminal-host-plan.md).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_buf.h"
#include "fyai_call_pane.h"
#include "fyai_fleet_ops.h"
#include "fyai_host.h"
#include "fyai_storage.h"
#include "fyai_term_host.h"
#include "fyai_tools.h"
#include "fyai_turn.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_SESSION

static enum fyai_term_host call_pane_host(struct fyai_ctx *ctx)
{
	const char *name = ctx->cfg->terminal_host;
	enum fyai_term_host host = FYAI_TERM_HOST_TILES;

	if (name && !strcmp(name, "auto"))
		host = fyai_term_host_detect();
	else if (!name || fyai_term_host_parse(name, &host))
		host = FYAI_TERM_HOST_TILES;
	/* tmux needs TMUX_PANE to know which pane to split. */
	if (host == FYAI_TERM_HOST_TMUX && fy_str_empty(getenv("TMUX_PANE")))
		host = FYAI_TERM_HOST_TILES;
	return fyai_term_host_external(host) ? host : FYAI_TERM_HOST_TILES;
}

bool fyai_call_find(struct fyai_ctx *ctx, const char *id, fy_generic *callp,
		    fy_generic *outp, fy_generic *outputsp, bool *donep)
{
	fy_generic cur, msg, type, head, gid, outputs, o, msgs, dos;
	struct fyai_branch b;
	fy_generic root;
	const char *t;

	*callp = *outp = fy_invalid;
	*outputsp = fy_seq_empty;
	outputs = fy_seq_empty;
	*donep = false;
	/*
	 * Read the stored branches. A running session has no published root
	 * until it stores a turn, so it falls back to its own last message.
	 */
	root = fyai_branches_snapshot(ctx);
	if (fyai_branch_lookup(fy_get(root, "branches", fy_invalid),
			       fyai_ctx_branch(ctx), &b))
		head = b.head;
	else if (fy_is_valid(ctx->turn->last_message))
		head = ctx->turn->last_message;
	else
		return false;
	fyai_turn_foreach(cur, head) {
		msgs = fy_get(cur, "messages", fy_seq_empty);
		fy_foreach(msg, msgs) {
			gid = fy_get(msg, "call_id", fy_invalid);
			if (strcmp(fy_castp(&gid, ""), id))
				continue;
			type = fy_get(msg, "type", fy_invalid);
			t = fy_castp(&type, "");
			if (!strcmp(t, "function_call") ||
			    !strcmp(t, "shell_call"))
				*callp = msg;
			else if (!strcmp(t, "function_call_output") ||
				 !strcmp(t, "shell_call_output"))
				*outp = fy_get(msg, "output", fy_invalid);
		}
		/* Collect the display records of the exchange of the call. A
		 * turn that has a user message and not the call starts a later
		 * exchange: drop the records so far. */
		if (fy_is_invalid(*callp) && fyai_turn_has_user_message(cur))
			outputs = fy_seq_empty;
		else {
			dos = fy_get(cur, "display_outputs", fy_seq_empty);
			fy_foreach(o, dos)
				outputs = fy_append(ctx->transient->gb,
						    outputs, o);
		}
		if (fy_is_valid(*callp)) {
			*outputsp = outputs;
			*donep = fy_is_valid(*outp);
			return true;
		}
	}
	return false;
}

/* True when the stored message @msg is a call of a tool. */
static bool call_is_call(fy_generic msg)
{
	fy_generic type = fy_get(msg, "type", fy_invalid);
	const char *t = fy_castp(&type, "");

	return !strcmp(t, "function_call") || !strcmp(t, "shell_call");
}

/* The messages of the branch in order, oldest first. */
static fy_generic call_flat(struct fy_generic_builder *gb, fy_generic head)
{
	fy_generic cur, msgs, rev = fy_seq_empty, flat = fy_seq_empty;
	size_t i, n;

	fyai_turn_foreach(cur, head) {
		msgs = fy_get(cur, "messages", fy_seq_empty);
		for (n = fy_len(msgs); n; n--)
			rev = fy_append(gb, rev,
					fy_get_at(msgs, n - 1));
	}
	for (n = fy_len(rev), i = n; i; i--)
		flat = fy_append(gb, flat,
				 fy_get_at(rev, i - 1));
	return flat;
}

bool fyai_call_group(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *id, fy_generic *callsp, fy_generic *outsp,
		     fy_generic *outputsp, bool *donep)
{
	fy_generic call, out, flat, msg, gid, type, root, head;
	struct fyai_branch b;
	size_t n, at, lo, hi, j, k;
	const char *t;
	bool all, parallel;

	*callsp = *outsp = fy_seq_empty;
	root = fyai_branches_snapshot(ctx);
	if (fyai_branch_lookup(fy_get(root, "branches", fy_invalid),
			       fyai_ctx_branch(ctx), &b))
		head = b.head;
	else
		head = ctx->turn->last_message;
	flat = call_flat(gb, head);
	n = fy_len(flat);
	for (at = 0; at < n; at++) {
		msg = fy_get_at(flat, at);
		gid = fy_get(msg, "call_id", fy_invalid);
		if (call_is_call(msg) && !strcmp(fy_castp(&gid, ""), id))
			break;
	}
	/* The stored messages do not hold it: the group is the call alone. */
	if (at == n) {
		if (!fyai_call_find(ctx, id, &call, &out, outputsp, donep))
			return false;
		*callsp = fy_append(gb, *callsp, call);
		*outsp = fy_append(gb, *outsp,
				   fy_is_valid(out) ? out : fy_null);
		return true;
	}
	/*
	 * The calls of one response stand side by side, before their outputs.
	 * The turn runs the calls that can run in parallel as one group with
	 * one diff, and each other call alone with its own: the group of a call
	 * is the parallel calls of its response, or the call itself.
	 */
	parallel = fyai_tool_call_parallel_eligible(ctx, fy_get_at(flat, at));
	for (lo = at; lo && call_is_call(fy_get_at(flat, lo - 1)); lo--)
		;
	for (hi = at; hi + 1 < n && call_is_call(fy_get_at(flat, hi + 1)); hi++)
		;
	*donep = true;
	for (j = lo; j <= hi; j++) {
		call = fy_get_at(flat, j);
		if (j != at && (!parallel ||
				!fyai_tool_call_parallel_eligible(ctx, call)))
			continue;
		gid = fy_get(call, "call_id", fy_invalid);
		out = fy_null;
		for (k = hi + 1; k < n; k++) {
			msg = fy_get_at(flat, k);
			type = fy_get(msg, "type", fy_invalid);
			t = fy_castp(&type, "");
			if ((strcmp(t, "function_call_output") &&
			     strcmp(t, "shell_call_output")))
				continue;
			type = fy_get(msg, "call_id", fy_invalid);
			if (!strcmp(fy_castp(&type, ""), fy_castp(&gid, ""))) {
				out = fy_get(msg, "output", fy_null);
				break;
			}
		}
		if (fy_is_null(out))
			*donep = false;
		*callsp = fy_append(gb, *callsp, call);
		*outsp = fy_append(gb, *outsp, out);
	}
	/* Find the records last: they stand in the transient builder. */
	return fyai_call_find(ctx, id, &call, &out, outputsp, &all);
}

/* Return the pane title: the description of the call, else the tool name. */
static char *call_title(struct fyai_ctx *ctx, const char *id)
{
	fy_generic call, out, outs, desc;
	const char *d, *name;
	bool done;

	if (!fyai_call_find(ctx, id, &call, &out, &outs, &done)) {
		return strdup("call");
	}
	desc = fy_get(fyai_tool_call_args(ctx, call), "description",
		      fy_invalid);
	d = fy_castp(&desc, "");
	name = fyai_tool_call_name(ctx, call);
	return strdup(!fy_str_empty(d) ? d : !fy_str_empty(name) ? name : "call");
}

int fyai_call_pane_open(struct fyai_ctx *ctx, const char *call)
{
	enum fyai_term_host host = call_pane_host(ctx);
	const char *branch = fyai_ctx_branch(ctx);
	char exe[PATH_MAX], cwd[PATH_MAX], *pane = NULL, *title;
	struct fyai_buf args = { 0 };
	const char *argv[8];
	ssize_t n;
	int rc = -1;

	if (fy_str_empty(call) || fy_str_empty(branch))
		return -1;
	title = call_title(ctx, call);
	if (!title)
		return -1;
	if (fyai_term_host_external(host)) {
		n = fyai_host_executable_path(exe, sizeof(exe) - 1);
		if (n > 0 && getcwd(cwd, sizeof(cwd))) {
			exe[n] = '\0';
			argv[0] = exe;
			argv[1] = "-b";
			argv[2] = branch;
			argv[3] = "session";
			argv[4] = "call";
			argv[5] = call;
			argv[6] = NULL;
			if (!fyai_term_host_open(host, argv, title, cwd,
						 NULL, false, true, &pane)) {
				free(pane);
				free(title);
				return 0;
			}
		}
		fyai_warning(ctx, "%s could not open a pane for the call; it "
			     "shows in a tile", fyai_term_host_name(host));
	}
	/* With no external host, or after a failure, use a tile of the work pane. */
	if (fyai_buf_append(&args, "-b ") || fyai_shell_quote(&args, branch) ||
	    fyai_buf_append(&args, " session call ") ||
	    fyai_shell_quote(&args, call) ||
	    fyai_buf_append(&args, " --no-title"))
		goto out;
	rc = fyai_fleet_tile(ctx, args.data, title, true, true, NULL);
out:
	free(args.data);
	free(title);
	return rc;
}
