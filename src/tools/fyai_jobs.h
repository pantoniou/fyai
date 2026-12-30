/*
 * fyai_jobs.h - the tool jobs component
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_JOBS_H
#define FYAI_JOBS_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <stdbool.h>

struct fyai_agent_bg_run;
struct fyai_btw_run;
struct fyai_diag;
#include "fyai_monitor_source.h"
#include "fyai_subagents_source.h"

struct fyai_fenced_stream;
struct fyai_loop;
struct fyai_monitor_run;
struct fyai_patch_display;
struct fyai_shell_session;
struct fyai_tool_job;
struct fyrpc_conn;

/*
 * The work that the tool calls of a run start: the live tool jobs, the side
 * questions, the background sub-agents, the monitors, the named terminal
 * sessions, the control channel of a tool child, and what a call shows while
 * it runs. The component stands on the loop and reports into the
 * diagnostics. The owner is struct fyai_app.
 */
/*
 * The blocks of the transcript that a client shows for the terminals of a
 * worker. They are no job of this process, but Ctrl-T gives them the keys
 * like a local block: @keys lists the live ones, @input takes what is typed,
 * @focus tells that the keys came or went, and @repaint draws a block again.
 */
struct fyai_inline_remote {
	size_t (*keys)(void *data, uintptr_t *out, size_t max);
	void (*input)(void *data, uintptr_t key, const char *bytes,
		      size_t len);
	void (*focus)(void *data, uintptr_t key, bool focused);
	void (*repaint)(void *data, uintptr_t key);
	/* Whether the prompt addresses the block, which then takes no keys. */
	bool (*addressed)(void *data, uintptr_t key);
	/* Whether the block is a sub-agent, not a shell of one. */
	bool (*agent)(void *data, uintptr_t key);
};

struct fyai_jobs {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_diag *diag;

	struct fyai_tool_job *tools;		/* live jobs, for a resize */
	struct fyai_btw_run *btw;		/* side questions in this session */
	struct fyai_agent_bg_run *agent_bg;	/* background sub-agents */
	struct fyai_monitor_run *monitors;	/* running monitors */
	struct fyai_monitor_source monitor_src;	/* monitor event source */
	struct fyai_subagents_source subagents_src;	/* sub-agent events */
	/*
	 * Named terminal sessions, each one a process of its own. The view of
	 * a session lives here and so outlives the process that drove it.
	 */
	struct fyai_shell_session *sessions;
	struct fyai_fenced_stream *stream;	/* live progressive shell output */
	/* Resolved patch display data, indexed by tool-call ID. */
	struct fyai_patch_display *patch_views;
	/* Resolved display data for the active patch call. */
	char *patch_display;
	/* Forked tool control channel. */
	struct fyrpc_conn *rpc;
	char *submit_error;
	/* Set once a tool row has been drawn live. */
	bool output_displayed;
	/* The inline terminals of a worker, set by its client. */
	const struct fyai_inline_remote *inline_remote;
	void *inline_remote_data;
};

void fyai_jobs_init(struct fyai_jobs *jobs, struct fyai_loop *loop,
		    struct fyai_diag *diag);
/* The live stream and the patch display of the parent are not the child's. */
void fyai_jobs_abandon(struct fyai_jobs *jobs);
/*
 * Returns true if any tool job, side question, background sub-agent, monitor,
 * or active shell session job is running.
 */
bool fyai_jobs_active(const struct fyai_jobs *jobs);

#endif
