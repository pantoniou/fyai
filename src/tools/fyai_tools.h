/* SPDX-License-Identifier: MIT */
#ifndef FYAI_TOOLS_H
#define FYAI_TOOLS_H

#include "fyai.h"

/*
 * Escape and the interrupt character are the program's, and leave a view this
 * program draws itself. The keys that move the keyboard between tiles and back
 * to the prompt are keys of the surface mode of the terminal library, bound in
 * ui_keys_configure().
 */
#define FYAI_KEY_ESC 0x1b
#define FYAI_KEY_INTR 0x03

struct fyai_tool_job;
struct fyai_sink_band;
struct jsonrpc_conn;
struct fyai_tool_job_group;
struct fyai_mcp_call_request;
struct fytim_surface;
typedef void (*fyai_tool_group_complete_fn)(
		struct fyai_tool_job_group *group, void *userdata);
typedef void (*fyai_mcp_call_complete_fn)(
		struct fyai_mcp_call_request *request, void *userdata);

/*
 * Drop the state that a forked child copied from its parent and must not use:
 * the display, the sessions, the jobs and the connections. Ends nothing.
 */
void fyai_ctx_fork_disown(struct fyai_ctx *ctx);

/* Map the exec_command wire name to the internal shell tool name. */
#define FYAI_TOOL_EXEC_WIRE_NAME "exec_command"
const char *fyai_tool_name_canonical(const char *name);
/*
 * The state of the terminal session @name for a wait: NULL while it runs, a
 * report in malloc'd text when it has ended, and *knownp false when there is
 * no such session.
 */
char *fyai_shell_session_ended_text(struct fyai_ctx *ctx, const char *name,
				    bool *knownp);

void fyai_print_tool_call(struct fyai_ctx *ctx, fy_generic tool_call,
			  bool execute);
/* Store the resolved display form of @tool_call. */
void fyai_patch_display_record(struct fyai_ctx *ctx, fy_generic tool_call,
			       const char *unified);
/* Repaint the work band after the patch is resolved. */
void fyai_patch_band_refresh(struct fyai_ctx *ctx, fy_generic tool_call);
/* The resolved patch of @tool_call, or NULL if there is none. */
const char *fyai_patch_display_text(struct fyai_ctx *ctx, fy_generic tool_call);
/* Release every resolved patch of the context. */
void fyai_patch_display_clear(struct fyai_ctx *ctx);

/* Send tool progress to the parent through JSON-RPC. */
void fyai_tool_progress_emit(struct fyai_ctx *ctx, const char *data, size_t len);
/* Whether a queued wait report still names a live owner. */
bool fyai_event_agent_live(struct fyai_ctx *ctx, const char *branch);
bool fyai_event_session_live(struct fyai_ctx *ctx, const char *name);
fy_generic fyai_execute_tool_call(struct fyai_ctx *ctx, fy_generic tool_call,
				  bool *okp);
/* Return a short failure cause, or NULL. The caller owns the string. */
char *fyai_tool_error_cause(fy_generic result);
/*
 * What a tool call can do to the files of the project: nothing, as a read does
 * (0); change them in a way that its own display shows, as a patch does (1); or
 * run a program that can change anything, as a shell, a terminal session, a
 * sub-agent or a tool of a server does (2).
 */
int fyai_tool_call_file_effect(struct fyai_ctx *ctx, fy_generic tool_call);

bool fyai_tool_call_parallel_eligible(struct fyai_ctx *ctx,
				      fy_generic tool_call);
/* The canonical tool name of @tool_call, in the transient builder. */
const char *fyai_tool_call_name(struct fyai_ctx *ctx, fy_generic tool_call);
/*
 * Format the title row for a call of tool @name with @args, without a trailing
 * newline. @args may contain only partial arguments; when empty, format only
 * the tool name. The caller owns the returned string.
 */
char *fyai_tool_call_label(struct fyai_ctx *ctx, const char *name,
			   fy_generic args);
/* The parsed arguments of @tool_call, or fy_invalid; transient. */
fy_generic fyai_tool_call_args(struct fyai_ctx *ctx, fy_generic tool_call);
/* The ID that the result of @tool_call answers, in the transient builder. */
const char *fyai_tool_call_id(struct fyai_ctx *ctx, fy_generic tool_call);
/*
 * @tool_call with @args as its arguments, in the transient builder. A native
 * shell call stays as it is. fy_invalid when @args cannot be encoded.
 */
fy_generic fyai_tool_call_set_args(struct fyai_ctx *ctx, fy_generic tool_call,
				   fy_generic args);
struct fyai_tool_job *fyai_tool_job_submit(struct fyai_ctx *ctx,
					    fy_generic tool_call);
bool fyai_tool_job_done(const struct fyai_tool_job *job);
/* Serve the control channel of an executed tool child. Does not return. */
int fyai_tool_child_exec_serve(struct fyai_ctx *ctx);
/* Repaint the title of the live agent tile that owns @branch. */
/*
 * The transport execution of the live sub-agent of this process that @name
 * designates: its branch, or the name it was delegated under. 0 when there is
 * none or the agent has no transport execution.
 */
/*
 * Send @result as the response to request @rpc_id of the live job that owns
 * @branch. Returns -1 when that job has gone.
 */
int fyai_tool_agent_respond(struct fyai_ctx *ctx, const char *branch,
			    long long rpc_id, fy_generic result);
uint64_t fyai_tool_agent_transport_exec(struct fyai_ctx *ctx, const char *name);
/* Borrow the branch of a live direct sub-agent, including one still admitting. */
const char *fyai_tool_agent_live_branch(struct fyai_ctx *ctx, const char *name);
/* True while a foreground agent call blocks this owner on @conn. */
bool fyai_tool_agent_foreground_wait(struct fyai_ctx *ctx,
				     struct jsonrpc_conn *conn);
void fyai_tool_agent_title_refresh(struct fyai_ctx *ctx, const char *branch);
bool fyai_tools_active(const struct fyai_ctx *ctx);
/*
 * End every named terminal session. A session lives for one invocation.
 * @force does not wait for a program to leave, which is what an interrupt asks.
 */
void fyai_shell_sessions_release(struct fyai_ctx *ctx, bool force);
/* Release the turn sessions, sparing shells the user opened. */
void fyai_shell_sessions_release_turn(struct fyai_ctx *ctx);
/*
 * The display closes: drop every surface that a session or a job holds, and
 * the animation that paints it. The programs keep running.
 */
void fyai_tools_display_closed(struct fyai_ctx *ctx);
/* Release completed side-question panels at session close. */
void fyai_tools_btw_panels_close(struct fyai_ctx *ctx);
/* Dismiss the focused completed side-question panel. */
bool fyai_tools_btw_dismiss_focused(struct fyai_ctx *ctx);
/* True when @sf is a completed side-question panel. */
bool fyai_tools_btw_surface(struct fyai_ctx *ctx, struct fytim_surface *sf);
/* True for the tile of a bang command whose program ended and that stays
 * until the user dismisses it. */
bool fyai_tools_kept_surface(struct fyai_ctx *ctx,
			     const struct fytim_surface *sf);

/* True when a terminal session owns this call's display. */
bool fyai_shell_session_display(struct fyai_ctx *ctx, fy_generic tool_call);

/* Tell every live tool child that the terminal of the user changed size. */
void fyai_tool_jobs_resize(struct fyai_ctx *ctx, int rows, int cols);
/* Publish what every live tile has drawn since the last frame. */
/*
 * Paint again each block of the transcript whose separation from the rows
 * above it changed: text that arrived above a block moves it. The frame calls
 * it before it draws.
 */
void fyai_tools_inline_refence(struct fyai_ctx *ctx);
void fyai_tool_surfaces_publish(struct fyai_ctx *ctx);
/* Return true while a terminal owns a work-pane surface. */
bool fyai_tool_surfaces_active(const struct fyai_ctx *ctx);

void fyai_tool_job_cancel(struct fyai_tool_job *job);
/* Route a surface control request to its owner. */
/*
 * The text of the cells (@row0,@col0) to (@row1,@col1) of the screen of the
 * tile @sf, in reading order, without trailing blanks. NULL when the tile
 * shows no terminal screen or its program asks for mouse motion. The caller frees it.
 */
char *fyai_tools_surface_text(struct fyai_ctx *ctx, struct fytim_surface *sf,
			      int row0, int col0, int row1, int col1);
void fyai_tools_surface_request(struct fyai_ctx *ctx, struct fytim_surface *sf,
				int delta);
/* Focus the named tile, or the first tile when @name is empty. */
const char *fyai_tools_zoom(struct fyai_ctx *ctx, const char *name);
/* Cycle focus through the prompt and live tiles. */
bool fyai_tools_focus_next(struct fyai_ctx *ctx);
/*
 * Whether a sub-agent block of the transcript holds the keys. The agent draws
 * its own input pane then, and the prompt of this session gives way to it.
 */
bool fyai_tools_inline_agent_focused(struct fyai_ctx *ctx);
/* Count active user shells, model shells, and sub-agents. */
/*
 * Write @len bytes to the program of the terminal session @name, as the keys
 * of its focused tile go: the keys of a remote client. A finished command of
 * the user takes Escape or q to dismiss it. Returns 0, or -1 when no live
 * session has the name.
 */
int fyai_tools_session_input(struct fyai_ctx *ctx, const char *name,
			     const char *data, size_t len);
/*
 * For the client of a remote session, which shows the session @name: give its
 * terminal @rows and @cols, through the barrier of a local resize; close it
 * (@force ends the program at once); or drop the screen that stays after its
 * program. Return -1 when no session has the name.
 */
/* Tell the sub-agent @name whether the client is at its tile; -1 when none. */
int fyai_tools_session_focus(struct fyai_ctx *ctx, const char *name, bool focused);
int fyai_tools_session_resize(struct fyai_ctx *ctx, const char *name,
			      int rows, int cols);
int fyai_tools_session_close(struct fyai_ctx *ctx, const char *name,
			     bool force);
int fyai_tools_session_dismiss(struct fyai_ctx *ctx, const char *name);
/* Apply a changed configuration to the live sessions and jobs. */
void fyai_tools_config_changed(struct fyai_ctx *ctx);
/* Focus visible tile @sf. Return false if it cannot receive keyboard focus. */
bool fyai_tools_focus_tile(struct fyai_ctx *ctx, struct fytim_surface *sf);
/* Focus the prompt without changing pane geometry. */
void fyai_tools_focus_prompt(struct fyai_ctx *ctx);
/* List or terminate live shell sessions and sub-agents. */
/* The live shell sessions and sub-agents: name, kind, and state, in @gb. */
fy_generic fyai_tools_sessions_data(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb);
/*
 * Stop the live shell session, sub-agent, monitor or daemon @name, or close
 * its side-question panel. *@actionp says what was done.
 */
int fyai_tools_kill(struct fyai_ctx *ctx, const char *name,
		    const char **actionp);
/*
 * Stop all that fyai_tools_kill() can name and the event sources that the
 * model started. Returns a sequence of {action, name} in @gb.
 */
fy_generic fyai_tools_kill_all(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb);
/* Return the pane and keyboard focus to the prompt. */
void fyai_tools_unzoom(struct fyai_ctx *ctx);
/* Give the keys to the prompt: the action of Ctrl-] on a surface. */
void fyai_tools_keys_to_prompt(struct fyai_ctx *ctx);
/* Start a user-owned TTY shell in the work pane. */
int fyai_tools_bang(struct fyai_ctx *ctx, const char *command, int rows,
		    int cols);
/*
 * Start a nested fyai @command in a work-pane tile like fyai_tools_bang(),
 * but unconfined so the client can reach the server socket blocked by the
 * shell sandbox. Preserves only this session's API key env var and displays
 * @title instead of the command line.
 */
int fyai_tools_split(struct fyai_ctx *ctx, const char *command,
		     const char *title);
/*
 * fyai_tools_split() that, only with @focus, gives the tile the keys and
 * keeps it after its program ends, for the user to read. The name of its
 * terminal session (split-N), which the calls below take, goes to *@namep
 * when fyai knows it. With @still the tile shows a steady mark, not the
 * animated running one: its program is a viewer.
 */
int fyai_tools_split_tile(struct fyai_ctx *ctx, const char *command,
			  const char *title, bool still, bool focus,
			  const char **namep);
/* The names of the live split tiles, as a sequence in @gb. */
fy_generic fyai_tools_split_names(struct fyai_ctx *ctx,
				  struct fy_generic_builder *gb);
/* Close the live split tile @name. -1 when none is. */
int fyai_tools_split_close(struct fyai_ctx *ctx, const char *name);
/* Give the live split tile @name the keys. -1 when none is. */
int fyai_tools_split_focus(struct fyai_ctx *ctx, const char *name);
/*
 * The size that the tile of a bang of @command gets now, in *@rowsp and
 * *@colsp, or 0 when the display has no layout: the client of a remote
 * session starts the program of the worker at that size, as a local tile
 * starts it.
 */
int fyai_tools_bang_size(struct fyai_ctx *ctx, const char *command,
			 int *rowsp, int *colsp);

/*
 * What reaches the program of a terminal session that runs in a remote
 * worker, which @name names there: the keys, a size, a close (@force ends it
 * at once), and the dismissal of a screen that stays after its program.
 */
struct fyai_tools_remote {
	void (*input)(void *data, const char *name, const char *bytes,
		      size_t len);
	void (*resize)(void *data, const char *name, int rows, int cols);
	void (*close)(void *data, const char *name, bool force);
	void (*dismiss)(void *data, const char *name);
};

struct fyai_shell_session;

/* The terminal session named @name, or NULL. */
struct fyai_shell_session *fyai_shell_session_find(struct fyai_ctx *ctx,
						   const char *name);

/*
 * Mirror the terminal session that @item, an item of the work store of a
 * worker, names: a session of this process whose program runs in the worker.
 * It has the tile or the block, the chrome and the keys that a local session
 * has; @remote takes what goes to the program, with @data. NULL with a
 * diagnostic when it cannot be made.
 */
struct fyai_shell_session *fyai_tools_mirror_open(struct fyai_ctx *ctx,
		fy_generic item, const struct fyai_tools_remote *remote,
		void *data);
struct fyai_terminal_view;
/* Draw @view in the inline block @key of the transcript; @done presents it
 * with the outcome @ok. Zero when drawn. */
int fyai_tools_inline_view(struct fyai_ctx *ctx, uintptr_t key,
			   const char *title, struct fyai_terminal_view *view,
			   int rows, size_t frame, bool done, bool ok,
			   bool agent);
/* Give the mirror the bytes that the program of the worker wrote. */
void fyai_tools_mirror_feed(struct fyai_shell_session *sess,
			    const char *data, size_t len);
/*
 * Take the size and the end of the program from a new @item of the worker.
 * True when the size changed: a resize drops what the program drew once, so
 * the caller replays the text of the worker over the view.
 */
bool fyai_tools_mirror_update(struct fyai_shell_session *sess, fy_generic item);
/* The worker dropped the session: drop the mirror. */
void fyai_tools_mirror_drop(struct fyai_shell_session *sess);
/*
 * Confine this process as the tool sandbox confines a tool call. Call it in a
 * child that runs a program, after the child enters its view. Returns 0, or -1
 * with the cause raised.
 */
int fyai_tools_confine(struct fyai_ctx *ctx);
struct fyai_fsview;
/* Merge configured tool policy with mandatory native view confinement. */
int fyai_tools_confine_native_view(struct fyai_ctx *ctx, const struct fyai_fsview *view);

/* Told that a program the user runs through fyai ended: its exit code, or
 * the signal that ended it. */
typedef void (*fyai_tools_exit_fn)(void *userdata, int exit_code, int signal);

/*
 * Run @command for the user in a tile of the work pane, which takes the pane
 * and the keys, and call @done from the loop when the program ends. The
 * session stays owned by the tools; the caller keeps the pointer only until
 * @done runs. Returns NULL with a diagnostic when it cannot start.
 */
struct fyai_shell_session *
fyai_tools_user_program(struct fyai_ctx *ctx, const char *command,
			fyai_tools_exit_fn done, void *userdata);
/*
 * Run @command, a program of the configuration, as fyai_tools_user_program()
 * runs an editor, in a tile named @prefix-N. It runs without the shell
 * sandbox and keeps the credentials that the sequence @env_keep names.
 */
struct fyai_shell_session *
fyai_tools_config_program(struct fyai_ctx *ctx, const char *command,
			  const char *prefix, fy_generic env_keep,
			  fyai_tools_exit_fn done, void *userdata);
/* Ask the program of @sess to end; @done still runs when it does. */
void fyai_tools_user_program_close(struct fyai_shell_session *sess);
/* Stop telling the owner when the program of @sess ends. */
void fyai_tools_user_program_forget(struct fyai_shell_session *sess);
fy_generic fyai_tool_job_collect(struct fyai_ctx *ctx,
				 struct fyai_tool_job *job, bool *okp);

struct fyai_tool_job_group *
fyai_tool_job_group_create_notify(struct fyai_ctx *ctx,
				  fyai_tool_group_complete_fn complete,
				  void *userdata);
struct fyai_tool_job_group *
fyai_tool_job_group_create_open(struct fyai_ctx *ctx,
				fyai_tool_group_complete_fn complete,
				void *userdata);
int fyai_tool_job_group_add(struct fyai_tool_job_group *group,
			    fy_generic tool_call);
/* Take and clear @pending when a new call enters the group. */
int fyai_tool_job_group_add_pending(struct fyai_tool_job_group *group,
				    fy_generic tool_call, struct fyai_sink_band **pending);
/*
 * A regular submission seals and starts the FIFO immediately. An open group
 * may accept parallel calls while a model response is still streaming; seal()
 * declares that no more calls will arrive. Job callbacks park completions
 * and fill available FIFO slots. A sealed group notifies its owner whenever
 * additional calls park so the owner can collect them in order. Collection
 * is non-blocking and valid for any call reported by ready().
 */
int fyai_tool_job_group_submit(struct fyai_tool_job_group *group);
int fyai_tool_job_group_seal(struct fyai_tool_job_group *group);
void fyai_tool_job_group_service(struct fyai_tool_job_group *group);
/* True when call @index of a sealed group has ended and can be collected. */
bool fyai_tool_job_group_ready(const struct fyai_tool_job_group *group,
			       size_t index);
bool fyai_tool_job_group_done(const struct fyai_tool_job_group *group);
size_t fyai_tool_job_group_count(const struct fyai_tool_job_group *group);
void fyai_tool_job_group_cancel(struct fyai_tool_job_group *group);
int fyai_tool_job_group_collect(struct fyai_tool_job_group *group,
				size_t index, fy_generic *result, bool *okp);
void fyai_tool_job_group_destroy(struct fyai_tool_job_group *group);

int fyai_mcp_refresh(struct fyai_mcp *mc);
/* Return true if MCP server @name is registered as an event source. */
/* True if a server named @name is configured, running or not. */
bool fyai_mcp_has_server(struct fyai_mcp *mc, const char *name);
bool fyai_mcp_is_source(struct fyai_mcp *mc, const char *name);
/*
 * Inject a synthetic event of @kind with @data into MCP source @name, using
 * @id or generating one (returned in *@idp). Validates and routes the event
 * locally without notifying the server. Returns 0, or -1 with a diagnostic
 * if the source is inactive or rejects the event.
 */
int fyai_mcp_event_inject(struct fyai_mcp *mc, const char *name,
			  const char *kind, const char *id, fy_generic data,
			  const char **idp);
/* Return true if any MCP server in @mc acts as an event source. */
bool fyai_mcp_has_sources(const struct fyai_mcp *mc);
/* Build a malloc'd --mcp-config JSON string exposing event sources to workers. */
char *fyai_mcp_source_config(const struct fyai_mcp *mc);
/* Return the MCP tool list for server @name, allocated in @gb. */
fy_generic fyai_mcp_server_tools(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb, const char *name);
/* Fire concurrent server startup without waiting; observe fyai_mcp_settled()
 * then call fyai_mcp_publish_tools(). fyai_mcp_refresh() is the sync wrapper. */
int fyai_mcp_start(struct fyai_mcp *mc);
bool fyai_mcp_settled(struct fyai_mcp *mc);
/*
 * Start server @name of @config for this invocation, beside the servers of
 * the configuration. Its tools are published as theirs are.
 */
int fyai_mcp_add(struct fyai_mcp *mc, const char *name, fy_generic config);
/*
 * Start server @name whose frames the caller carries: @send takes each
 * frame, and the caller gives each frame of the server to
 * jsonrpc_conn_tunnel_receive() on *@connp. The connection lives until MCP
 * stops.
 */
int fyai_mcp_add_tunnel(struct fyai_mcp *mc, const char *name,
			int (*send)(void *userdata, fy_generic frame),
			void *userdata, struct jsonrpc_conn **connp);
/*
 * Register an externally attached event source (doc/event-attach-sdd.md).
 * Fails with a reason in *@whyp if @name is already claimed. Outbound frames
 * use @send; call fyai_mcp_attach_begin() to start the handshake and feed
 * inbound frames via fyai_mcp_attach_receive().
 */
int fyai_mcp_attach(struct fyai_mcp *mc, const char *name,
		    int (*send)(void *userdata, fy_generic frame),
		    void (*lost)(void *userdata), void *userdata,
		    const char **whyp);
/* Return a malloc'd copy of the persisted cursor for source @name, or NULL. */
char *fyai_mcp_attach_cursor(struct fyai_mcp *mc, const char *name);
void fyai_mcp_attach_begin(struct fyai_mcp *mc, const char *name);
void fyai_mcp_attach_receive(struct fyai_mcp *mc, const char *name,
			     fy_generic frame);
void fyai_mcp_detach(struct fyai_mcp *mc, const char *name);
/* True when MCP is on: by the configuration, or by an added server. */
bool fyai_mcp_enabled(const struct fyai_mcp *mc);
void fyai_mcp_publish_tools(struct fyai_mcp *mc);
/* Whether a server that is ready has resources. */
bool fyai_mcp_has_resources(struct fyai_mcp *mc);
/* Send the schema of @name, of a large catalogue, in later requests. */
void fyai_mcp_tool_activate(struct fyai_mcp *mc, const char *name);
bool fyai_mcp_server_name_valid(const char *name);
/* Hold the scope of the exchange while the source @name lives. */
void fyai_mcp_source_hold(struct fyai_mcp *mc, const char *name);
/*
 * The tools of the live servers (of @server only when not NULL) as rows:
 * server, tool, title, hints and the first line of the description. The
 * hints are "!" for destructiveHint without readOnlyHint, "ro", "idem" and
 * "open"; they do not change what the model may call.
 */
fy_generic fyai_mcp_tools_data(struct fyai_mcp *mc,
			       struct fy_generic_builder *gb,
			       const char *server);

/*
 * The live MCP connections: server, state, transport, auth, tools, expiry,
 * endpoint, and last error, in @gb. An empty sequence with none.
 */
fy_generic fyai_mcp_status_data(struct fyai_mcp *mc,
				struct fy_generic_builder *gb);
/*
 * The event sources, the servers configured with events: name, state
 * (starting, up, down, failed, no-events), credits, the counts of received,
 * delivered, rejected and resent events, the number of kinds, and the last
 * event as one line.
 */
fy_generic fyai_mcp_sources_rows(struct fyai_mcp *mc,
				 struct fy_generic_builder *gb);
/* Whether @name is a server configured with events. */
bool fyai_mcp_source_known(struct fyai_mcp *mc, const char *name);
/* Whether the source @name starts or is up, so it can still send an event. */
bool fyai_mcp_source_up(struct fyai_mcp *mc, const char *name);
/*
 * Stop the source @name that the model started: false when there is no
 * such source, with the reason in *@whyp when it is one that cancel does
 * not stop (a configured source).
 */
bool fyai_mcp_source_stop(struct fyai_mcp *mc, const char *name,
			  const char **whyp);
/*
 * The lines of the live panel for the MCP servers: {title, mark, last,
 * quiet}, mark one of running, ok, failed. A server that starts or is down
 * always has one; a source that is up has one, quiet, when @sources. The
 * client puts them in the panels store of the UI model as "mcp".
 */
fy_generic fyai_mcp_live_rows(struct fyai_mcp *mc,
			      struct fy_generic_builder *gb, bool sources);
int fyai_mcp_login(struct fyai_mcp *mc, const char *name);
int fyai_mcp_logout(struct fyai_mcp *mc, const char *name);
fy_generic fyai_mcp_tools(struct fyai_mcp *mc);
bool fyai_mcp_deferred(struct fyai_mcp *mc);
bool fyai_mcp_tool_active(struct fyai_mcp *mc, const char *name);
bool fyai_mcp_tool_name(const char *name);
struct fyai_mcp_call_request *
fyai_mcp_call_submit(struct fyai_mcp *mc, const char *name,
		     fy_generic args, fyai_mcp_call_complete_fn complete,
		     void *userdata);
/*
 * A request of the skills extension to @server, answered with the result as
 * it is, at most @max bytes of JSON. @method must be a string that stays.
 */
struct fyai_mcp_call_request *
fyai_mcp_request_submit(struct fyai_mcp *mc, const char *server,
			const char *method, fy_generic params, size_t max,
			fyai_mcp_call_complete_fn complete, void *userdata);
/*
 * {server, config, directory_read, entries} of each ready server that has
 * skills, built in @gb.
 */
fy_generic fyai_mcp_skill_servers(struct fyai_mcp *mc,
				  struct fy_generic_builder *gb);
struct fyai_mcp_call_request *
fyai_mcp_resource_submit(struct fyai_mcp *mc, fy_generic args,
			 fyai_mcp_call_complete_fn complete, void *userdata);
void fyai_mcp_call_cancel(struct fyai_mcp_call_request *request);
bool fyai_mcp_call_done(const struct fyai_mcp_call_request *request);
fy_generic fyai_mcp_call_collect(struct fyai_mcp_call_request *request,
				 bool *okp);
void fyai_mcp_call_destroy(struct fyai_mcp_call_request *request);
void fyai_mcp_cleanup(struct fyai_mcp *mc);
int fyai_mcp_stop(struct fyai_mcp *mc);
bool fyai_mcp_stop_done(const struct fyai_mcp *mc);
void fyai_mcp_stop_finish(struct fyai_mcp *mc);

/*
 * Move a malloc'd result into the transient builder and free it. A NULL text
 * is a failure that errno describes.
 */
fy_generic fyai_tool_take_text(struct fyai_ctx *ctx, char *text);

/*
 * Execute a single named built-in tool (read_file, write_file, apply_patch,
 * shell, ask_user) with already-parsed @args, returning the result generic in
 * ctx->transient_gb. Shared by the model tool-use loop, the fork-per-tool
 * sandbox path, and the `fyai tool` verb.
 */
fy_generic fyai_tool_run_one(struct fyai_ctx *ctx, const char *name,
			     fy_generic args, bool *okp);

/*
 * `fyai tool <name> [json]` verb: a one-shot sandboxed tool sub-execution of
 * self. Sets up a transient builder, parses the JSON arguments (from argv or
 * stdin), sanitizes the environment, applies the arena's sandbox policy to this
 * process irreversibly, runs the single tool, and prints the result. Because
 * the process is the confined context, no fork is needed.
 */
int fyai_run_tool_verb(struct fyai_ctx *ctx);

/*
 * Resolve a path of the sandbox configuration: absolute as it is, "~" against
 * $HOME, else against @base. Returns an allocated absolute path, or NULL.
 */
char *fyai_sandbox_resolve_path(const char *base, const char *p);

#endif
