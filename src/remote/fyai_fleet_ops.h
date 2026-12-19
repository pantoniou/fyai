/* SPDX-License-Identifier: MIT */
#ifndef FYAI_FLEET_OPS_H
#define FYAI_FLEET_OPS_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_ctx;

/*
 * Fleet operations rooted at the current directory's fleet root
 * (doc/fyai-fleet-sdd.md), backing both the `fleet` CLI and tool. Functions
 * populate output in @gb and return 0, or -1 on error.
 *
 * Because a process can map only one fixed-address arena at a time, read
 * operations called from a process with an open arena delegate to a child
 * `fleet` subprocess and collect its rows.
 */

/* List sessions as {project, branch, state, attached, pid, task, parent}. */
int fyai_fleet_rows_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 fy_generic *rowsp);

/*
 * Filter @rows (from fyai_fleet_rows_list()) to @project and its descendants.
 * NULL or empty @project returns all rows.
 */
fy_generic fyai_fleet_rows_in(struct fy_generic_builder *gb, fy_generic rows,
			      const char *project);

/* Scan projects as {project, sessions, live}. */
int fyai_fleet_rows_scan(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 fy_generic *rowsp);

/* List root-session tasks as {id, session, name, state, text}. */
int fyai_fleet_rows_tasks(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			  fy_generic *rowsp);

/*
 * Case-insensitive all-words search across project, branch, description, task
 * text, and the last FYAI_FLEET_SEARCH_TURNS turns. Returns up to @limit rows
 * of {name, kind, where, text} with a snippet around the first matched term.
 */
#define FYAI_FLEET_SEARCH_TURNS	20
#define FYAI_FLEET_SEARCH_MAX	50
int fyai_fleet_rows_search(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			   const char *query, long long limit, fy_generic *rowsp);

/* Read the last @turns turns of session @name oldest-first as {role, text}. */
int fyai_fleet_rows_read(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			 const char *name, long long turns, fy_generic *rowsp);

/* Default fleet/max_live cap on concurrent members per root session. */
#define FYAI_FLEET_MAX_LIVE	8

/*
 * Adopt a user-started live session @name (PROJECT:BRANCH or local BRANCH)
 * into this root session: assign lineage, record a task with @text (published
 * immediately if @publish, else staged), and start supervision. Sets *@idp if
 * non-NULL. Returns 0, or -1 if not a root, not live, or at fleet/max_live.
 */
int fyai_fleet_adopt(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *name, const char *text, bool publish,
		     long long *idp);

/* True if this root session is below fleet/max_live. */
bool fyai_fleet_has_room(struct fyai_ctx *ctx);

/*
 * Dispatch queued tasks oldest-first while under fleet/max_live. Started
 * members are supervised and reported via `[session 'NAME' started: ...]`;
 * unstartable tasks are marked dropped. Task updates are staged for the next
 * publish. Returns the count started.
 */
int fyai_fleet_dequeue(struct fyai_ctx *ctx);
/*
 * Start the member for task @id with record @task under this root. Persists
 * the task record before launch so a root crash does not lose tracking.
 */
int fyai_fleet_task_dispatch(struct fyai_ctx *ctx, fy_generic id, fy_generic task);

/*
 * Start a session in @project (relative to fleet root) on @branch (default:
 * `fleet/<slug-of-task>`) with initial message @task. Records parent lineage
 * when called from a session, and tracks a task on root sessions (published if
 * @publish, else staged for the in-flight turn). Sets *@resultp to
 * {project, branch, name, task}.
 */
int fyai_fleet_start(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *project, const char *task, const char *branch,
		     bool publish, fy_generic *resultp);

/*
 * Create project @project under the fleet root (directories and arena via
 * fyai_arena_create()). Rejects `.`, `..`, and symlinks escaping the tree;
 * existing projects are preserved. Copies this session's config without
 * fleet/root, or uses `fyai init` defaults when @default_config is true. If
 * @task is non-NULL, also starts a session via fyai_fleet_start(). Sets
 * *@resultp to {project, created} plus start fields when @task is given.
 */
int fyai_fleet_create(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		      const char *project, const char *task, const char *branch,
		      bool default_config, bool publish, fy_generic *resultp);

/* Set task @id on this root session to "open", "done", or "dropped". */
int fyai_fleet_task_mark(struct fyai_ctx *ctx, const char *id, const char *state,
			 bool publish);

/*
 * True if this session belongs to the topmost project with fleet/root set
 * (enables supervision and the `fleet` tool). Cached per run.
 */
bool fyai_fleet_is_root(struct fyai_ctx *ctx);

/* Open tasks of this root session as an id-keyed mapping (may be empty). */
fy_generic fyai_fleet_tasks_open(struct fyai_ctx *ctx);

/* Restart session @name (PROJECT:BRANCH) on its branch with no new message. */
int fyai_fleet_revive(struct fyai_ctx *ctx, const char *name);

/*
 * Normalize @name (local BRANCH or PROJECT:BRANCH) to root-relative
 * PROJECT:BRANCH in @gb, or return NULL on error.
 */
const char *fyai_fleet_name_full(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
				 const char *name);

/*
 * Resolve jump target @name to PROJECT:BRANCH in @gb. If @name names a
 * project without a branch, picks `main` or its first session.
 */
const char *fyai_fleet_jump_name(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb, const char *name);

/*
 * Exec this process into a client for session @name (starting it if not live),
 * using watch mode when another client is already attached, or always with
 * @watch_only, which refuses a session that is not live. @ret sets the
 * `/root` return target (doc/fyai-fleet-sdd.md, section 11). Sets *@watchp.
 */
int fyai_fleet_attach(struct fyai_ctx *ctx, const char *name, const char *ret,
		      bool watch_only, bool *watchp);

/* The title of a tile that shows a session for `fleet top`: PREFIX NAME. */
#define FYAI_FLEET_TILE_PREFIX	"fleet "

/*
 * Launch fyai with @args (a quoted command line after the program) in a
 * work-pane split tile titled @title, which gets the keys with @focus and, with @still, shows a
 * steady mark in place of the running one; the
 * name of its terminal session (split-N) is in *@namep when known. Runs
 * unsandboxed because the shell sandbox blocks access to the server socket;
 * passes the terminal theme variant via FYAI_TERMINAL_VARIANT.
 */
int fyai_fleet_tile(struct fyai_ctx *ctx, const char *args, const char *title,
		    bool still, bool focus, const char **namep);

/*
 * Do the tile request @request of `fleet top` in this session: `open`
 * {name, view} opens a tile titled FYAI_FLEET_TILE_PREFIX NAME that runs
 * `fleet pane --view VIEW -- NAME` and does not take the keys, and answers
 * {tile}, the name of its terminal session; `close` and `focus` {tile} close
 * it or give it the keys; `list` answers {tiles}, the names of the live
 * split tiles. The answer is in @gb; *@errp says why it failed.
 */
fy_generic fyai_fleet_tile_request(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   fy_generic request, const char **errp);

/*
 * The row of `fleet list` for the session @name (BRANCH or PROJECT:BRANCH)
 * in *@rowp, or fy_invalid when the fleet has none. -1 when the list of the
 * fleet fails.
 */
int fyai_fleet_row(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		   const char *name, fy_generic *rowp);

/*
 * Send the supervisor request @subtype with @fields to the live session
 * @name, as fyai_fleet_supervise() does for a session that runs, and give
 * the answer of its worker in @gb in *@answerp (fy_invalid with none). It
 * starts no stored session.
 */
int fyai_fleet_supervise_answer(struct fyai_ctx *ctx, const char *name,
				const char *subtype, fy_generic fields,
				struct fy_generic_builder *gb,
				fy_generic *answerp);

/* Forward a supervisor control request to live session @name. */
int fyai_fleet_supervise(struct fyai_ctx *ctx, const char *name,
			 const char *subtype, fy_generic fields);

/* Terminate live session @name; *@busyp is set if a turn was active. */
int fyai_fleet_close(struct fyai_ctx *ctx, const char *name, bool force,
		     bool *busyp);

/*
 * Terminate every live session in @project and its descendants (NULL or empty
 * for the entire fleet) except @skip. Individual refusals are recorded rather
 * than aborting. Sets *@rowsp to {name, state, busy, why} with state "ended"
 * or "refused". Returns 0, or -1 if the fleet cannot be enumerated.
 */
int fyai_fleet_kill(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		    const char *project, bool force, const char *skip,
		    fy_generic *rowsp);

#endif
