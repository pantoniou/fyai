/* SPDX-License-Identifier: MIT */
/*
 * session terminal: show one terminal session of a live session in this
 * terminal, as the pane of a terminal manager shows it
 * (doc/fyai-terminal-host-plan.md).
 *
 * The program stays where it runs, under the worker of the session: its
 * sandbox, its record in the transcript and what the model reads of it are
 * those of any terminal session. This process watches the session, writes
 * the bytes of the terminal to its own terminal as they are, and sends the
 * keys typed here, its size and, when its terminal hangs up, the close of
 * the program. It ends when the program ends.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_config.h"
#include "fyai_event.h"
#include "fyai_fleet.h"
#include "fyai_remote.h"
#include "fyai_sink.h"
#include "fyai_uimodel.h"
#include "fyai_uistores.h"

#define FYAI_MODULE FYAIEM_SESSION

/* How long a session may take to register with a server that just started. */
#define TERM_REGISTER_MS	10000
/* How long the worker may take to answer the close of the program, in ms. */
#define TERM_CLOSE_MS		1000

/* Clear the screen before the first bytes of a text, and what a program may
 * leave set when its bytes stop: the screen, the cursor, the mouse. */
#define TERM_CLEAR	"\033[H\033[2J"
#define TERM_RESET	"\033[?2026l\033[?1049l\033[?1000l\033[?1002l" \
			"\033[?1003l\033[?1006l\033[?2004l\033[?25h\033[0m"

struct term_attach {
	struct fyai_ctx *ctx;
	struct fyai_remote_subscription *sub;
	const char *name;		/* the terminal session */
	const char *session;		/* PROJECT:BRANCH or BRANCH, for messages */
	long long source;		/* the text that shows it, or 0 */
	size_t shown;			/* bytes of it written here */
	bool tty;			/* this terminal is a terminal */
	bool snapshot, snapshotted;	/* in the snapshot; after it */
	bool found, gone, exited, ended, missing, sized;
	bool close_sent, close_done;	/* the close of the program, answered */
	char close_id[32];		/* the request id of the close */
	char *close_error;		/* why the worker refused it, or NULL */
	int exit_code, signal;
	/* Keys that came before the attach found the terminal; they go then. */
	struct fyai_buf early;
	struct fyai_event_source *keys, *winch;
};

static struct fyai_ctx *term_ctx(const struct term_attach *a)
{
	return a->ctx;
}

static void term_out(struct term_attach *a, const char *data, size_t len)
{
	if (len)
		(void)fyai_sink_write(term_ctx(a)->out->sink, FYAI_SINK_MACHINE,
				      data, len);
}

/* Tell the program the size of this terminal. */
/* Send @len keys to the program. */
static void term_send_keys(struct term_attach *a, const char *keys, size_t len)
{
	if (len)
		(void)fyai_remote_subscription_send(a->sub, "fyai_terminal_input",
			fy_mapping("name", a->name, "data", fy_string_size(keys, len)),
			NULL, 0);
}

static void term_size(struct term_attach *a)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(term_ctx(a));
	struct winsize ws;

	if (!a->tty || !a->found || !gb ||
	    ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) || !ws.ws_row || !ws.ws_col)
		return;
	a->sized = true;
	(void)fyai_remote_subscription_send(a->sub, "fyai_terminal_size",
		fy_mapping(gb, "name", a->name, "rows", (long long)ws.ws_row,
			   "cols", (long long)ws.ws_col), NULL, 0);
}

/* Write what the terminal of the session drew since the last call. */
static void term_service(struct term_attach *a)
{
	struct fyai_ctx *ctx = term_ctx(a);
	fy_generic items, item = fy_invalid, it, term;
	const char *text;
	long long source;
	size_t len;

	items = fy_get(fyai_uimodel_get(ctx, FYAI_UI_WORK), "items", fy_seq_empty);
	fy_foreach(it, items)
		if (fy_equal(fy_get(it, "name", fy_invalid), a->name) &&
		    !fy_equal(fy_get(it, "kind", fy_invalid), "agent"))
			item = it;
	if (fy_is_invalid(item)) {
		if (a->found)
			a->gone = true;
		else if (a->snapshotted)
			a->missing = true;
		return;
	}
	term = fy_get(item, "terminal", fy_invalid);
	source = fy_get(term, "source", 0LL);
	if (!a->found) {
		/* The screen starts clear: the text holds what it shows. */
		a->found = true;
		a->source = source;
		if (a->tty)
			term_out(a, TERM_CLEAR, strlen(TERM_CLEAR));
		term_size(a);
		term_send_keys(a, a->early.data, a->early.len);
		free(a->early.data);
		memset(&a->early, 0, sizeof(a->early));
	}
	/* A new text starts again from a snapshot of the screen. */
	if (source != a->source) {
		a->source = source;
		a->shown = 0;
		if (a->tty)
			term_out(a, TERM_CLEAR, strlen(TERM_CLEAR));
	}
	if (source > 0) {
		text = fyai_uimodel_text(ctx, source, &len);
		if (text && len > a->shown) {
			term_out(a, text + a->shown, len - a->shown);
			a->shown = len;
		}
	}
	if (fy_get(item, "exited", false)) {
		a->exited = true;
		a->exit_code = (int)fy_get(item, "exit_code", 0LL);
		a->signal = (int)fy_get(item, "signal", 0LL);
	}
}

/* A frame of the worker: the model of its UI, or the end of the watch. */
static void term_frame(void *data, fy_generic frame)
{
	struct term_attach *a = data;
	struct fyai_ctx *ctx = term_ctx(a);
	const char *subtype;
	fy_generic payload;
	const char *bytes;

	if (fy_is_invalid(frame)) {
		a->ended = true;
		return;
	}
	/* The answer to the close: the worker answered the earlier requests. */
	if (a->close_sent &&
	    fy_equal(fy_get(frame, "type", fy_invalid), "control_response")) {
		payload = fy_get(frame, "response", fy_invalid);
		if (fy_equal(fy_get(payload, "request_id", fy_invalid), a->close_id)) {
			a->close_done = true;
			if (fy_equal(fy_get(payload, "subtype", fy_invalid), "error"))
				a->close_error = strdup(fy_get(payload, "error", "?"));
		}
		return;
	}
	if (!fy_equal(fy_get(frame, "type", fy_invalid), "fyai"))
		return;
	subtype = fy_get(frame, "subtype", "");
	if (!strcmp(subtype, "snapshot")) {
		if (fy_equal(fy_get(frame, "phase", fy_invalid), "begin"))
			a->snapshot = true;
		else if (a->snapshot) {
			a->snapshotted = true;
			term_service(a);
		}
		return;
	}
	/* The changes that came before the snapshot are in it. */
	if (!a->snapshot)
		return;
	if (!strcmp(subtype, "store")) {
		if (fyai_uimodel_mirror_store(ctx, fy_get(frame, "store", ""),
					      fy_get(frame, "root", fy_invalid)))
			fyai_diag_reset(fyai_ctx_diag(ctx));
	} else if (!strcmp(subtype, "text")) {
		payload = fy_get(frame, "data", fy_invalid);
		bytes = fy_castp(&payload, "");
		if (fyai_uimodel_mirror_text(ctx, fy_get(frame, "id", 0LL),
				fy_get(frame, "offset", (size_t)0), bytes,
				fy_is_string(payload) ? fy_len(payload) : 0,
				fy_get(frame, "closed", false)))
			fyai_diag_reset(fyai_ctx_diag(ctx));
	} else
		return;
	if (a->snapshotted)
		term_service(a);
}

/* Keys typed here go to the program as they are. */
static enum fyai_event_action term_keys(const struct fyai_event *ev)
{
	struct term_attach *a = ev->userdata;
	char buf[4096];
	const char *keys = buf;	/* a pointer: the macros take an array as a literal */
	ssize_t n;

	n = read(STDIN_FILENO, buf, sizeof(buf));
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return FYAIEA_CONTINUE;
	if (n <= 0) {
		/* The end of the input: the program goes on, and ends this. */
		fyai_event_source_remove(a->keys);
		a->keys = NULL;
		return FYAIEA_CONTINUE;
	}
	if (!a->found) {
		(void)fyai_buf_append_data(&a->early, buf, (size_t)n);
		return FYAIEA_CONTINUE;
	}
	term_send_keys(a, keys, (size_t)n);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action term_winch(const struct fyai_event *ev)
{
	term_size(ev->userdata);
	return FYAIEA_CONTINUE;
}

/* The session to watch: --in, else the branch that -b names. */
static int term_target(struct fyai_cmd_call *call, char **dirp,
		       const char **branchp, const char **sessionp)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *in = fyai_cmd_arg_str(call, "in");
	char *cwd;
	int rc;

	*dirp = NULL;
	if (!in) {
		fyai_error_check(ctx, ctx->cfg->branch_explicit && ctx->cfg->branch,
				 err, "session terminal: name the session with "
				 "--in SESSION or -b BRANCH");
		*branchp = ctx->cfg->branch;
		*sessionp = ctx->cfg->branch;
		return 0;
	}
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, cwd, err,
			 "session terminal: cannot read the current directory");
	rc = fyai_fleet_name_split(cwd, in, dirp, branchp);
	free(cwd);
	fyai_error_check(ctx, !rc, err, "session terminal: '%s' names no session",
			 in);
	*sessionp = in;
	return 0;
err:
	return -1;
}

/*
 * Take a hangup or SIGTERM that came while the attach connects. The pane
 * closed before the attach reached its terminal: the attach goes on until
 * it finds the terminal, and closes the program then, or the program runs
 * on with nothing that shows it.
 */
static bool term_take_hangup(struct fyai_ctx *ctx)
{
	bool hangup = fyai_loop_terminating(ctx->loop);

	fyai_loop_set_terminating(ctx->loop, false);
	fyai_loop_set_interrupted(ctx->loop, false);
	return hangup;
}

/*
 * Wait until the server of @dir lists the session @branch: a session that a
 * terminal drives registers with a server that started for its pane between
 * two steps of its loop. A hangup goes to *@hangupp and does not stop the
 * wait.
 */
static void term_wait_live(struct fyai_ctx *ctx, const char *dir,
			   const char *branch, bool *hangupp)
{
	fyai_event_ms_t deadline = fyai_event_now_ms() + TERM_REGISTER_MS;
	struct fy_generic_builder *gb;
	fy_generic sessions, session;
	char *cwd = dir ? NULL : getcwd(NULL, 0);
	char *root = fyai_fleet_project_of(dir ? dir : cwd);
	bool live = false;

	free(cwd);
	while (root && !live && fyai_event_now_ms() < deadline) {
		gb = fy_generic_builder_create(NULL);
		if (!gb)
			break;
		sessions = fyai_remote_project_sessions(root, gb);
		fy_foreach(session, sessions)
			if (fy_equal(fy_get(session, "branch", fy_invalid), branch))
				live = true;
		fy_generic_builder_destroy(gb);
		if (!live && fyai_event_loop_step(fyai_ctx_loop(ctx), 50) < 0)
			break;
		*hangupp |= term_take_hangup(ctx);
	}
	free(root);
}

int fyai_cmd_session_terminal(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	struct term_attach a = { .ctx = ctx };
	struct termios saved, raw;
	fyai_event_ms_t deadline, connect_until;
	const char *branch;
	char *dir = NULL;
	bool rawmode = false, closing = false, hangup = false;
	bool taken;
	int rc = -1;

	a.name = fyai_cmd_arg_str(call, "name");
	if (term_target(call, &dir, &branch, &a.session))
		goto out;
	fyai_error_check(ctx, !fyai_uimodel_mirror(ctx, NULL, NULL), out,
			 "session terminal: cannot mirror the model of the session");
	/* The attach shows one terminal and nothing else: the renderer of the
	 * model must not draw the transcript or the log of the session over
	 * the program. */
	fyai_uistores_set_draw_off(ctx, true);
	connect_until = fyai_event_now_ms() + TERM_REGISTER_MS;
	term_wait_live(ctx, dir, branch, &hangup);
	/* A hangup stops the connect: connect again, once for each, while
	 * there is time. */
	for (;;) {
		a.sub = fyai_remote_watch_open(ctx, dir, branch, term_frame, &a);
		taken = term_take_hangup(ctx);
		hangup |= taken;
		if (a.sub || !taken || fyai_event_now_ms() >= connect_until)
			break;
		fyai_diag_reset(fyai_ctx_diag(ctx));
	}
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			 "terminal", "attach %s: %s%s", a.name,
			 a.sub ? "connected" : "not connected", hangup ? ", hangup" : "");
	if (!a.sub)
		goto out;
	fyai_error_check(ctx, !fyai_remote_subscription_send(a.sub, "initialize",
			 fy_mapping(call->gb, "fyai", fy_mapping(call->gb,
				    "model", 1LL)), NULL, 0), out,
			 "session terminal: cannot ask %s for its terminals",
			 a.session);
	a.tty = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
	if (a.tty && !tcgetattr(STDIN_FILENO, &saved)) {
		raw = saved;
		cfmakeraw(&raw);
		rawmode = !tcsetattr(STDIN_FILENO, TCSANOW, &raw);
	}
	/* An input that the loop cannot watch, such as /dev/null, gives no
	 * keys: the attach only shows the program. */
	if (fyai_event_add_fd(el, STDIN_FILENO, FYAIEV_READ, term_keys, &a,
			      &a.keys)) {
		fyai_diag_reset(fyai_ctx_diag(ctx));
		a.keys = NULL;
	}
	fyai_error_check(ctx, !a.tty || !fyai_event_add_signal(el, SIGWINCH,
						term_winch, &a, &a.winch),
			 out, "session terminal: cannot follow the size of this "
			 "terminal");
	while (!a.exited && !a.gone && !a.missing && !a.ended) {
		/* A hangup or a SIGTERM: the pane closed, and the program
		 * closes with it, as it closes with its tile. When one comes
		 * before the attach finds the terminal, wait for it, then
		 * close it. */
		if (fyai_loop_terminating(ctx->loop) || hangup) {
			if (a.found || fyai_event_now_ms() >= connect_until) {
				closing = true;
				break;
			}
			hangup |= term_take_hangup(ctx);
		}
		if (fyai_event_loop_step(el, 250) < 0 && errno != EINTR)
			break;
	}
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			 "terminal", "attach %s: found %d exited %d gone %d "
			 "missing %d ended %d closing %d", a.name, a.found, a.exited,
			 a.gone, a.missing, a.ended, closing);
	/* Wait for the answer to the close: the program closed when it came. */
	if (closing && a.found) {
		a.close_sent = !fyai_remote_subscription_send(a.sub,
			"fyai_terminal_close", fy_mapping(call->gb, "name", a.name,
							  "force", false),
			a.close_id, sizeof(a.close_id));
		deadline = fyai_event_now_ms() + TERM_CLOSE_MS;
		while (a.close_sent && !a.close_done && !a.ended &&
		       fyai_event_now_ms() < deadline &&
		       fyai_event_loop_step(el, 50) >= 0)
			;
		fyai_diag_tracef(fyai_ctx_diag(ctx),
				 "terminal", "attach %s: close sent %d done %d",
				 a.name, a.close_sent, a.close_done);
	}
	if (rawmode) {
		term_out(&a, TERM_RESET, strlen(TERM_RESET));
		(void)tcsetattr(STDIN_FILENO, TCSANOW, &saved);
		rawmode = false;
	}
	fyai_error_check(ctx, !a.missing, out,
			 "session terminal: %s has no terminal session '%s'",
			 a.session, a.name);
	fyai_error_check(ctx, !a.ended || a.exited || closing, out,
			 "session terminal: the session %s ended", a.session);
	/* The status of the program is the status of this command, unless
	 * this command closed it: the end of the program can come before the
	 * answer to the close, and the close succeeded. */
	if (a.exited && !closing)
		ctx->cfg->exit_status = a.signal ? 128 + a.signal :
					a.exit_code & 0xff;
	*result = fy_null;
	rc = 0;
out:
	if (rawmode)
		(void)tcsetattr(STDIN_FILENO, TCSANOW, &saved);
	if (a.keys)
		fyai_event_source_remove(a.keys);
	if (a.winch)
		fyai_event_source_remove(a.winch);
	fyai_remote_subscription_close(a.sub);
	free(a.early.data);
	free(a.close_error);
	free(dir);
	return rc;
}
