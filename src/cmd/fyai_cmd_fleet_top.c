/* SPDX-License-Identifier: MIT */
/*
 * `fleet pane` and `fleet top` (doc/fyai-fleet-top-plan.md).
 *
 * A pane is a terminal that runs `fyai fleet pane --view VIEW NAME`, whatever
 * opens it: `full` joins the session as `fleet attach` does, `compact`
 * watches it, and `question` shows its open question and answers it.
 *
 * `fleet top` is an overview of the fleet on a terminal of its own. It lists
 * every session with what it waits for, answers and messages them, and
 * opens panes through a host: Rex blocks (`rex`), the tiles of the fyai
 * session that runs it (`tiles`), or the terminal of the overview itself,
 * one pane at a time (`none`). A policy opens a pane for each session that
 * waits or runs, up to a limit, and closes it some time after the session
 * stops needing it; it never moves the keys.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include "fyai.h"
#include "fyai_branch.h"
#include "fyai_buf.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_config.h"
#include "fyai_event.h"
#include "fyai_fleet_ops.h"
#include "fyai_fleet_stream.h"
#include "fyai_host.h"
#include "fyai_sink.h"
#include "fyai_term_host.h"
#include "fyai_turn.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_SESSION

/* How often the overview reads the fleet again, in ms. */
#define TOP_REFRESH_MS		1000
/* How long a pane that the policy no longer wants stays, by default, in ms. */
#define TOP_HOLD_MS		5000
/* How often the overview asks its host which panes are still open, in ms. */
#define TOP_ALIVE_MS		3000
/* The most panes the overview keeps, and the default of the policy. */
#define TOP_PANES_MAX		16
#define TOP_PANES_DEFAULT	4
/* The most sessions that a user closed a pane of, that the policy skips. */
#define TOP_DISMISSED_MAX	64
/* How long a command of the host may take, in ms. */
#define TOP_HOST_TIMEOUT_MS	5000
/* How often the question pane reads the fleet again, in ms. */
#define PANE_REFRESH_MS		1000

/* ---- fleet pane ---------------------------------------------------------- */
/* Write @len bytes of @data to the terminal: the bytes of a screen that this
 * file draws itself, which the sink passes on as they are. */
static void top_out(struct fyai_ctx *ctx, const char *data, size_t len)
{
	if (len)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, data, len);
}

/* Format and write a line of the question pane. */
static void pane_say(struct fyai_ctx *ctx, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
static void pane_say(struct fyai_ctx *ctx, const char *fmt, ...)
{
	char *text = NULL;
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vasprintf(&text, fmt, ap);
	va_end(ap);
	if (n > 0)
		top_out(ctx, text, (size_t)n);
	free(text);
}


static volatile sig_atomic_t top_resized, top_stopped;

static void top_on_winch(int sig)
{
	(void)sig;
	top_resized = 1;
}

static void top_on_term(int sig)
{
	(void)sig;
	top_stopped = 1;
}

/*
 * The signals that a loop of this file takes while it runs: the event loop
 * of fyai holds SIGTERM and SIGHUP blocked for its signalfd, and nothing
 * reads it while a pane or the overview waits on the terminal. A close of
 * the tile or the block of a pane hangs it up and terminates it.
 */
struct top_signals {
	struct sigaction winch, term, hup;
	sigset_t mask;
};

static void top_signals_take(struct top_signals *ts)
{
	struct sigaction sa;
	sigset_t unblock;

	top_resized = top_stopped = 0;
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = top_on_winch;
	(void)sigaction(SIGWINCH, &sa, &ts->winch);
	sa.sa_handler = top_on_term;
	(void)sigaction(SIGTERM, &sa, &ts->term);
	(void)sigaction(SIGHUP, &sa, &ts->hup);
	sigemptyset(&unblock);
	sigaddset(&unblock, SIGTERM);
	sigaddset(&unblock, SIGHUP);
	sigaddset(&unblock, SIGWINCH);
	(void)sigprocmask(SIG_UNBLOCK, &unblock, &ts->mask);
}

static void top_signals_give(struct top_signals *ts)
{
	(void)sigprocmask(SIG_SETMASK, &ts->mask, NULL);
	(void)sigaction(SIGWINCH, &ts->winch, NULL);
	(void)sigaction(SIGTERM, &ts->term, NULL);
	(void)sigaction(SIGHUP, &ts->hup, NULL);
}

/* Print the question @q of the session @name, numbered as an answer takes. */
static void pane_question_show(struct fyai_ctx *ctx, const char *name,
			       fy_generic q)
{
	const char *header = fy_get(q, "header", "");
	fy_generic option;
	long long n = 0;

	pane_say(ctx, "\n%s asks%s%s%s:\n\n  %s\n\n", name, *header ? " (" : "",
	       header, *header ? ")" : "", fy_get(q, "text", ""));
	fy_foreach(option, fy_get(q, "options", fy_seq_empty))
		pane_say(ctx, "  %lld. %s\n", ++n, fy_castp(&option, ""));
	if (fy_get(q, "count", 1LL) > 1)
		pane_say(ctx, "\nThis is a set of %lld questions: answer it in the "
		       "session (`fleet attach %s`).\n",
		       fy_get(q, "count", 1LL), name);
	else
		pane_say(ctx, "\nAnswer with a number or any other text, then Enter.\n");
	pane_say(ctx, "> ");
}

/*
 * The question view: show the open question of @name and send each line
 * that the user types as its answer, naming the question so that an answer
 * typed for a question that another client answered settles nothing. Reads
 * the fleet again every PANE_REFRESH_MS. Ends at the end of the input.
 */
static int pane_question(struct fyai_ctx *ctx, const char *name)
{
	struct fy_generic_builder *gb = NULL;
	char shown[96] = "", state[32] = "";
	struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
	struct top_signals ts;
	fy_generic row, q, fields, answer;
	char *line = NULL;
	size_t cap = 0;
	ssize_t len;
	const char *id, *st;
	int rc = -1, n;

	top_signals_take(&ts);
	for (;;) {
		if (top_stopped) {
			rc = 0;
			goto out;
		}
		if (gb)
			fy_generic_builder_destroy(gb);
		gb = fy_generic_builder_create(NULL);
		fyai_error_check(ctx, gb, out, "fleet pane: out of memory");
		if (fyai_fleet_row(ctx, gb, name, &row))
			goto out;
		fyai_error_check(ctx, fy_is_valid(row), out,
				 "fleet pane: no session '%s'", name);
		q = fy_get(row, "question", fy_invalid);
		id = fy_is_mapping(q) ? fy_get(q, "id", "") : "";
		st = fy_get(row, "state", "?");
		if (strcmp(id, shown)) {
			snprintf(shown, sizeof(shown), "%s", id);
			if (*id)
				pane_question_show(ctx, name, q);
			state[0] = '\0';
		}
		if (!*id && strcmp(state, st)) {
			snprintf(state, sizeof(state), "%s", st);
			pane_say(ctx, "\n%s is %s; no question is open.\n", name, st);
				}
		n = poll(&pfd, 1, PANE_REFRESH_MS);
		if (n < 0 && errno == EINTR)
			continue;
		fyai_error_check(ctx, n >= 0, out, "fleet pane: cannot wait for input");
		if (!n)
			continue;
		len = getline(&line, &cap, stdin);
		if (len < 0) {
			rc = 0;
			goto out;
		}
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			line[--len] = '\0';
		if (!len)
			continue;
		if (!*shown) {
			pane_say(ctx, "No question is open; nothing was sent.\n");
					continue;
		}
		fields = fy_mapping(gb, "answer", (const char *)line,
				    "request", (const char *)shown);
		if (fyai_fleet_supervise_answer(ctx, name, "fyai_session_answer",
						fields, gb, &answer)) {
					fyai_diag_drain(fyai_ctx_diag(ctx));
			pane_say(ctx, "> ");
		} else
			pane_say(ctx, "Answered.\n");
		}
out:
	top_signals_give(&ts);
	free(line);
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc;
}

int fyai_cmd_fleet_pane(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *name = fyai_cmd_arg_str(call, "name");
	const char *view = fyai_cmd_arg_str(call, "view");
	bool watch = false;

	if (!view)
		view = "full";
	if (!strcmp(view, "question")) {
		name = fyai_fleet_name_full(ctx, call->gb, name);
		if (!name || pane_question(ctx, name))
			return -1;
		*result = fy_mapping(call->gb, "name", name, "view", view,
				     "question", true);
		return 0;
	}
	fyai_error_check(ctx, !strcmp(view, "full") || !strcmp(view, "compact"),
			 err, "fleet pane: the view is full, compact or question");
	if (fyai_fleet_attach(ctx, name, NULL, !strcmp(view, "compact"), &watch))
		return -1;
	*result = fy_mapping(call->gb, "name", name, "view", view,
			     "watch", watch);
	return 0;
err:
	return -1;
}

/* ---- fleet top ----------------------------------------------------------- */

/* What the overview shows: every session, those that want a person, or
 * those that a server runs. */
enum top_filter {
	TOP_FILTER_ALL,
	TOP_FILTER_ATTENTION,
	TOP_FILTER_LIVE,
	TOP_FILTER_COUNT,
};

static const char *const top_filter_names[] = {
	[TOP_FILTER_ALL] = "all",
	[TOP_FILTER_ATTENTION] = "attention",
	[TOP_FILTER_LIVE] = "live",
};

/* What a prompt of the overview collects. */
enum top_prompt {
	TOP_PROMPT_NONE,
	TOP_PROMPT_ANSWER,
	TOP_PROMPT_MESSAGE,
	TOP_PROMPT_FILTER,
};

/* A pane that the overview opened. */
struct top_pane {
	char *name;		/* PROJECT:BRANCH */
	const char *view;	/* full, compact or question */
	char *id;		/* the block of Rex, or the title of the tile */
	bool pinned;		/* the user keeps it: the policy leaves it */
	bool manual;		/* opened by a key: the policy leaves it */
	int64_t unwanted;	/* when the policy stopped wanting it, or 0 */
};

struct fleet_top {
	struct fyai_ctx *ctx;
	enum fyai_term_host host;
	const char *tiles;	/* the session whose tiles are the panes */
	char exe[PATH_MAX];
	char cwd[PATH_MAX];
	/* The sessions, in the order that the overview draws them. The
	 * generics live in @gb until the next read. */
	struct fy_generic_builder *gb;
	fy_generic *rows;
	size_t count, shown;
	size_t *visible;	/* indexes of @rows that the filter keeps */
	size_t selected;	/* an index of @visible */
	size_t top;		/* the first row drawn */
	char selected_name[2 * 256 + 2];
	struct top_pane panes[TOP_PANES_MAX];
	size_t npanes;
	/* The sessions whose pane a user closed, with what they were doing:
	 * the policy opens no pane for them until that changes. */
	char *dismissed[TOP_DISMISSED_MAX];
	size_t ndismissed;
	int max_panes;
	long long hold_ms;	/* fleet/top/hold_ms */
	bool auto_panes;
	enum top_filter filter;
	char text_filter[1024];
	enum top_prompt prompt;
	char input[1024];
	char prompt_for[2 * 256 + 2];
	char prompt_request[96];
	char message[256];
	char escape[16];
	size_t escape_len;
	int rows_n, cols_n;
	struct termios saved;
	bool raw, quit;
	int64_t refreshed, alive_checked;
	/* The fleet as its servers tell it, and the keys, on the event loop. */
	struct fyai_fleet_stream *stream;
	struct fyai_event_source *keys;
	bool changed;
};

static struct fyai_ctx *top_ctx(const struct fleet_top *t)
{
	return t->ctx;
}

static int64_t top_now(void)
{
	return fyai_event_now_ms();
}

/* Set the message of the status line. */
static void top_say(struct fleet_top *t, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
static void top_say(struct fleet_top *t, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(t->message, sizeof(t->message), fmt, ap);
	va_end(ap);
}

/*
 * Put the last diagnostic that a failed call left in the status line, with
 * @what before it, and drop it: the overview owns the screen, and a drain
 * would draw over it.
 */
static void top_fail(struct fleet_top *t, const char *what)
{
	struct fyai_diag *diag = fyai_ctx_diag(top_ctx(t));
	char *text = fyai_diag_string(diag), *line, *end;

	line = text ? text : NULL;
	if (line) {
		/* The last line that says something. */
		while ((end = strrchr(line, '\n')) && !end[1])
			*end = '\0';
		if ((end = strrchr(line, '\n')))
			line = end + 1;
		/* Leave the "fyai: error:" kind of prefix to the screen. */
		if ((end = strstr(line, "error: ")))
			line = end + strlen("error: ");
	}
	top_say(t, "%s: %s", what, line && *line ? line : "failed");
	free(text);
	fyai_diag_reset(diag);
}

/* ---- the terminal ---- */

static int top_term_enter(struct fleet_top *t)
{
	struct termios raw;
	struct winsize ws;

	if (tcgetattr(STDIN_FILENO, &t->saved))
		return -1;
	raw = t->saved;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
	raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw))
		return -1;
	t->raw = true;
	/* The alternate screen, no cursor. */
	top_out(top_ctx(t), "\033[?1049h\033[?25l", 14);
	if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_row && ws.ws_col) {
		t->rows_n = ws.ws_row;
		t->cols_n = ws.ws_col;
	} else {
		t->rows_n = 24;
		t->cols_n = 80;
	}
	return 0;
}

static void top_term_leave(struct fleet_top *t)
{
	if (!t->raw)
		return;
	top_out(top_ctx(t), "\033[?25h\033[?1049l", 14);
	(void)tcsetattr(STDIN_FILENO, TCSANOW, &t->saved);
	t->raw = false;
}

static void top_term_size(struct fleet_top *t)
{
	struct winsize ws;

	if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_row && ws.ws_col) {
		t->rows_n = ws.ws_row;
		t->cols_n = ws.ws_col;
	}
}

/* The pane of @name, or NULL. */
static struct top_pane *top_pane_of(struct fleet_top *t, const char *name)
{
	size_t i;

	for (i = 0; i < t->npanes; i++)
		if (!strcmp(t->panes[i].name, name))
			return &t->panes[i];
	return NULL;
}

static void top_pane_drop(struct fleet_top *t, struct top_pane *p)
{
	size_t i = (size_t)(p - t->panes);

	free(p->name);
	free(p->id);
	memmove(&t->panes[i], &t->panes[i + 1],
		(t->npanes - i - 1) * sizeof(t->panes[0]));
	t->npanes--;
}

/*
 * Ask the session of the tiles to do @action: open a pane of the session
 * @name with @view, or close or focus the tile @tile, or list the tiles.
 */
static int top_tiles(struct fleet_top *t, const char *action, const char *name,
		     const char *view, const char *tile, fy_generic *answerp)
{
	struct fy_generic_builder *gb = t->gb;
	fy_generic fields;

	fields = fy_mapping(gb, "action", action);
	if (name)
		fields = fy_assoc(gb, fields, "name", name);
	if (tile)
		fields = fy_assoc(gb, fields, "tile", tile);
	if (view)
		fields = fy_assoc(gb, fields, "view", view);
	return fyai_fleet_supervise_answer(top_ctx(t), t->tiles, "fyai_session_tile",
					   fields, gb, answerp);
}

/*
 * Run a pane of @name with @view on the terminal of the overview, and come
 * back to the overview when it ends: the host `none`.
 */
static int top_foreground(struct fleet_top *t, const char *name,
			  const char *view)
{
	const char *argv[] = { t->exe, "fleet", "pane", "--view", view, "--",
			       name, NULL };
	int status = 0;
	pid_t pid;

	top_term_leave(t);
	pid = fork();
	if (!pid) {
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (top_term_enter(t))
		t->quit = true;
	if (pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
		top_say(t, "the pane of %s ended with a failure", name);
		return -1;
	}
	return 0;
}

/* Open a pane of @name with @view on the host. */
static struct top_pane *top_pane_open(struct fleet_top *t, const char *name,
				      const char *view, bool manual)
{
	struct top_pane *p, *below = NULL;
	fy_generic answer;
	char *out = NULL;
	const char *id = NULL;
	size_t i;

	if (t->host == FYAI_TERM_HOST_NONE) {
		(void)top_foreground(t, name, view);
		return NULL;
	}
	if (t->npanes >= TOP_PANES_MAX) {
		top_say(t, "%d panes are open; close one first", TOP_PANES_MAX);
		return NULL;
	}
	if (t->host == FYAI_TERM_HOST_TILES) {
		if (top_tiles(t, "open", name, view, NULL, &answer)) {
			top_fail(t, "open a tile");
			return NULL;
		}
		id = fy_get(answer, "tile", (const char *)NULL);
	} else {
		const char *argv[] = { t->exe, "fleet", "pane", "--view", view,
				       "--", name, NULL };

		/* The first pane goes right of the overview, each next one
		 * below the last. */
		for (i = 0; i < t->npanes; i++)
			below = &t->panes[i];
		if (fyai_term_host_open(t->host, argv,
				fy_gb_intern_string(t->gb, fy_sprintfa("fyai %s", name)),
				t->cwd, below ? below->id : NULL, below != NULL,
				false, &out)) {
			top_say(t, "%s could not open a pane for %s",
				fyai_term_host_name(t->host), name);
			return NULL;
		}
		id = fy_gb_intern_string(t->gb, out);
		free(out);
	}
	if (!id || !*id) {
		top_say(t, "the pane of %s has no name to keep", name);
		return NULL;
	}
	p = &t->panes[t->npanes];
	memset(p, 0, sizeof(*p));
	p->name = strdup(name);
	p->id = strdup(id);
	p->view = view;
	p->manual = manual;
	if (!p->name || !p->id) {
		free(p->name);
		free(p->id);
		top_say(t, "out of memory");
		return NULL;
	}
	t->npanes++;
	return p;
}

/* Close the pane @p on the host and forget it. */
static void top_pane_close(struct fleet_top *t, struct top_pane *p)
{
	fy_generic answer;

	if (t->host == FYAI_TERM_HOST_TILES) {
		if (top_tiles(t, "close", NULL, NULL, p->id, &answer))
			fyai_diag_reset(fyai_ctx_diag(top_ctx(t)));
	} else if (fyai_term_host_external(t->host))
		(void)fyai_term_host_close(t->host, p->id);
	top_pane_drop(t, p);
}

/* Give the pane @p the keys. */
static void top_pane_focus(struct fleet_top *t, struct top_pane *p)
{
	fy_generic answer;

	if (t->host == FYAI_TERM_HOST_TILES) {
		if (top_tiles(t, "focus", NULL, NULL, p->id, &answer))
			top_fail(t, "focus");
	} else if (fyai_term_host_external(t->host) &&
		   fyai_term_host_focus(t->host, p->id))
		top_say(t, "%s could not focus the pane of %s",
			fyai_term_host_name(t->host), p->name);
}

/* ---- the sessions ---- */

/*
 * PROJECT:BRANCH of @row, and what it is doing as the key of a dismissal.
 * Macros: fy_sprintfa() is stack storage of the frame that calls it.
 */
#define top_row_name(row)						\
	fy_sprintfa("%s:%s", fy_get((row), "project", "."),		\
		    fy_get((row), "branch", ""))
#define top_row_key(row)						\
	fy_sprintfa("%s|%s|%s", fy_get((row), "project", "."),		\
		    fy_get((row), "branch", ""),				\
		    fy_is_mapping(fy_get((row), "question", fy_invalid)) ?	\
		    fy_get(fy_get((row), "question", fy_invalid), "id", "") :	\
		    fy_get((row), "state", ""))

/* PROJECT:BRANCH of @row in @buf, for a loop that names many rows. */
static const char *top_name_into(fy_generic row, char *buf, size_t size)
{
	snprintf(buf, size, "%s:%s", fy_get(row, "project", "."),
		 fy_get(row, "branch", ""));
	return buf;
}

/* The order of the states: what wants a person comes first. */
static int top_state_rank(const char *state)
{
	static const char *const order[] = {
		"waiting", "lost", "running", "idle", "stored",
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(order); i++)
		if (!strcmp(state, order[i]))
			return (int)i;
	return (int)ARRAY_SIZE(order);
}

static int top_row_compare(const void *a, const void *b)
{
	fy_generic ra = *(const fy_generic *)a, rb = *(const fy_generic *)b;
	long long sa, sb;
	int d;

	d = top_state_rank(fy_get(ra, "state", "")) -
	    top_state_rank(fy_get(rb, "state", ""));
	if (d)
		return d;
	/* The question that waits longest first. */
	sa = fy_get(fy_get(ra, "question", fy_invalid), "since", 0LL);
	sb = fy_get(fy_get(rb, "question", fy_invalid), "since", 0LL);
	if (sa != sb)
		return sa < sb ? -1 : 1;
	d = strcmp(fy_get(ra, "project", "."), fy_get(rb, "project", "."));
	return d ? d : strcmp(fy_get(ra, "branch", ""), fy_get(rb, "branch", ""));
}

static bool top_row_live(fy_generic row)
{
	return fy_any_equal(fy_get(row, "state", fy_invalid), "idle",
			    "running", "waiting");
}

static bool top_row_kept(struct fleet_top *t, fy_generic row)
{
	const char *state = fy_get(row, "state", "");

	if (t->filter == TOP_FILTER_ATTENTION &&
	    strcmp(state, "waiting") && strcmp(state, "lost"))
		return false;
	if (t->filter == TOP_FILTER_LIVE && !top_row_live(row))
		return false;
	if (t->text_filter[0] &&
	    !strstr(top_row_name(row), t->text_filter) &&
	    !strstr(fy_get(row, "title", ""), t->text_filter))
		return false;
	return true;
}

/* The selected session, or fy_invalid. */
static fy_generic top_selected(struct fleet_top *t)
{
	if (!t->shown || t->selected >= t->shown)
		return fy_invalid;
	return t->rows[t->visible[t->selected]];
}

/* Apply the filter, keeping the selected session selected. */
static void top_filter_apply(struct fleet_top *t)
{
	char buf[2 * 256 + 2];
	size_t i;

	t->shown = 0;
	t->selected = 0;
	for (i = 0; i < t->count; i++) {
		if (!top_row_kept(t, t->rows[i]))
			continue;
		if (!strcmp(top_name_into(t->rows[i], buf, sizeof(buf)),
			    t->selected_name))
			t->selected = t->shown;
		t->visible[t->shown++] = i;
	}
}

static void top_select(struct fleet_top *t, size_t index)
{
	fy_generic row;

	t->selected = index;
	row = top_selected(t);
	snprintf(t->selected_name, sizeof(t->selected_name), "%s",
		 fy_is_valid(row) ? top_row_name(row) : "");
}

/* Take the sessions that the stream has now. */
static void top_refresh(struct fleet_top *t)
{
	struct fy_generic_builder *gb;
	fy_generic rows, row, *list;
	size_t n = 0, *visible;

	t->refreshed = top_now();
	gb = fy_generic_builder_create(NULL);
	if (!gb) {
		top_say(t, "out of memory");
		return;
	}
	t->changed = false;
	rows = fy_gb_internalize(gb, fyai_fleet_stream_rows(t->stream));
	list = calloc(fy_len(rows) + 1, sizeof(*list));
	visible = calloc(fy_len(rows) + 1, sizeof(*visible));
	if (!list || !visible) {
		free(list);
		free(visible);
		fy_generic_builder_destroy(gb);
		top_say(t, "out of memory");
		return;
	}
	fy_foreach(row, rows)
		list[n++] = row;
	qsort(list, n, sizeof(*list), top_row_compare);
	free(t->rows);
	free(t->visible);
	if (t->gb)
		fy_generic_builder_destroy(t->gb);
	t->gb = gb;
	t->rows = list;
	t->visible = visible;
	t->count = n;
	top_filter_apply(t);
}

/* The row of @name, or fy_invalid. */
static fy_generic top_row(struct fleet_top *t, const char *name)
{
	char buf[2 * 256 + 2];
	size_t i;

	for (i = 0; i < t->count; i++)
		if (!strcmp(top_name_into(t->rows[i], buf, sizeof(buf)), name))
			return t->rows[i];
	return fy_invalid;
}

/* ---- the policy ---- */

/* The view that the policy wants for @row, or NULL for no pane. */
static const char *top_wanted(fy_generic row)
{
	const char *state = fy_get(row, "state", "");

	if (!strcmp(state, "waiting"))
		return "question";
	if (!strcmp(state, "running"))
		return "compact";
	return NULL;
}

static bool top_dismissed(struct fleet_top *t, const char *key)
{
	size_t i;

	for (i = 0; i < t->ndismissed; i++)
		if (!strcmp(t->dismissed[i], key))
			return true;
	return false;
}

static void top_dismiss(struct fleet_top *t, const char *key)
{
	char *copy;

	if (top_dismissed(t, key) || !(copy = strdup(key)))
		return;
	if (t->ndismissed == TOP_DISMISSED_MAX) {
		free(t->dismissed[0]);
		memmove(&t->dismissed[0], &t->dismissed[1],
			(TOP_DISMISSED_MAX - 1) * sizeof(t->dismissed[0]));
		t->ndismissed--;
	}
	t->dismissed[t->ndismissed++] = copy;
}

/*
 * Forget the panes that are no longer open on the host: a user closed
 * them. The policy does not open them again while their session does what
 * it did.
 */
static void top_alive(struct fleet_top *t)
{
	fy_generic answer, ids = fy_seq_empty, id, row;
	size_t i;
	bool found;

	t->alive_checked = top_now();
	if (t->host == FYAI_TERM_HOST_NONE || !t->npanes)
		return;
	if (t->host == FYAI_TERM_HOST_TILES) {
		if (top_tiles(t, "list", NULL, NULL, NULL, &answer)) {
			fyai_diag_reset(fyai_ctx_diag(top_ctx(t)));
			return;
		}
		ids = fy_get(answer, "tiles", fy_seq_empty);
	} else if (fyai_term_host_alive(t->host, t->gb, &ids))
		return;
	for (i = t->npanes; i-- > 0; ) {
		found = false;
		fy_foreach(id, ids)
			if (fy_equal(id, t->panes[i].id))
				found = true;
		if (found)
			continue;
		row = top_row(t, t->panes[i].name);
		if (fy_is_valid(row) && !t->panes[i].manual && !t->panes[i].pinned)
			top_dismiss(t, top_row_key(row));
		top_pane_drop(t, &t->panes[i]);
	}
}

/*
 * Open and close the panes of the policy: one for each session that waits
 * or runs, those that wait first, up to the limit. A pane that the policy
 * no longer wants goes after fleet/top/hold_ms; a pane whose session wants another
 * view gets it at once. Pinned and manual panes are the user's.
 */
static void top_policy(struct fleet_top *t)
{
	const char *view, *name;
	struct top_pane *p;
	int64_t now = top_now();
	fy_generic row;
	size_t i;

	if (!t->auto_panes || t->host == FYAI_TERM_HOST_NONE)
		return;
	for (i = t->npanes; i-- > 0; ) {
		p = &t->panes[i];
		if (p->pinned || p->manual)
			continue;
		row = top_row(t, p->name);
		view = fy_is_valid(row) ? top_wanted(row) : NULL;
		if (view && !strcmp(view, p->view)) {
			p->unwanted = 0;
			continue;
		}
		if (view) {
			/* The session asks now: the pane shows the question. */
			name = fy_gb_intern_string(t->gb, p->name);
			top_pane_close(t, p);
			(void)top_pane_open(t, name, view, false);
			continue;
		}
		if (!p->unwanted)
			p->unwanted = now;
		else if (now - p->unwanted >= t->hold_ms)
			top_pane_close(t, p);
	}
	for (i = 0; i < t->count && (int)t->npanes < t->max_panes; i++) {
		row = t->rows[i];
		view = top_wanted(row);
		name = top_row_name(row);
		if (!view || top_pane_of(t, name) ||
		    top_dismissed(t, top_row_key(row)))
			continue;
		(void)top_pane_open(t, fy_gb_intern_string(t->gb, name), view,
				    false);
	}
}

/* ---- drawing ---- */

/* The columns of the UTF-8 text @s, up to @len bytes. */
static int top_cols(const char *s, size_t len)
{
	mbstate_t st = { 0 };
	wchar_t wc;
	size_t n;
	int cols = 0, w;

	while (len) {
		n = mbrtowc(&wc, s, len, &st);
		if (n == (size_t)-1 || n == (size_t)-2) {
			memset(&st, 0, sizeof(st));
			n = 1;
			w = 1;
		} else {
			if (!n)
				n = 1;
			w = wcwidth(wc);
			if (w < 0)
				w = 1;
		}
		cols += w;
		s += n;
		len -= n;
	}
	return cols;
}

/*
 * Append @s to @out in exactly @width columns: cut at a character with an
 * ellipsis, or padded with blanks. Control characters become blanks.
 */
static void top_cell(struct fyai_buf *out, const char *s, int width)
{
	mbstate_t st = { 0 };
	size_t len = strlen(s), n;
	int used = 0, w, full;
	wchar_t wc;

	if (width <= 0)
		return;
	full = top_cols(s, len);
	while (len) {
		n = mbrtowc(&wc, s, len, &st);
		if (n == (size_t)-1 || n == (size_t)-2 || !n) {
			memset(&st, 0, sizeof(st));
			n = 1;
			wc = L'?';
		}
		w = wc < 0x20 || wc == 0x7f ? 1 : wcwidth(wc);
		if (w < 0)
			w = 1;
		if (used + w > width - (full > width ? 1 : 0))
			break;
		if (wc < 0x20 || wc == 0x7f)
			(void)fyai_buf_append_data(out, " ", 1);
		else
			(void)fyai_buf_append_data(out, s, n);
		used += w;
		s += n;
		len -= n;
	}
	if (full > width && used < width) {
		(void)fyai_buf_append(out, "…");
		used++;
	}
	while (used++ < width)
		(void)fyai_buf_append_data(out, " ", 1);
}

/* Append one line of @width columns, with its end cleared. */
static void top_line(struct fyai_buf *out, const char *attr, const char *s,
		     int width)
{
	if (attr)
		(void)fyai_buf_append(out, attr);
	top_cell(out, s, width);
	if (attr)
		(void)fyai_buf_append(out, "\033[0m");
	(void)fyai_buf_append(out, "\033[K\r\n");
}

/* How long ago @since was, short, in @buf. */
static const char *top_age(long long since, char *buf, size_t size)
{
	long long d = since > 0 ? (long long)time(NULL) - since : -1;

	if (d < 0)
		snprintf(buf, size, "%s", "");
	else if (d < 60)
		snprintf(buf, size, "%llds", d);
	else if (d < 3600)
		snprintf(buf, size, "%lldm", d / 60);
	else if (d < 86400)
		snprintf(buf, size, "%lldh", d / 3600);
	else
		snprintf(buf, size, "%lldd", d / 86400);
	return buf;
}

static const char *top_mark(const char *state)
{
	if (!strcmp(state, "waiting"))
		return "◆";
	if (!strcmp(state, "running"))
		return "●";
	if (!strcmp(state, "idle"))
		return "·";
	if (!strcmp(state, "lost"))
		return "!";
	return "-";
}

/* What a row says in its last column, in @buf when the function makes it. */
static const char *top_what(fy_generic row, char *buf, size_t size)
{
	fy_generic q = fy_get(row, "question", fy_invalid);

	if (fy_is_mapping(q))
		return fy_get(q, "text", "");
	if (!fy_str_empty(fy_get(row, "title", "")))
		return fy_get(row, "title", "");
	if (fy_is_int(fy_get(row, "task", fy_invalid))) {
		snprintf(buf, size, "task %lld", fy_get(row, "task", 0LL));
		return buf;
	}
	return "";
}

static void top_draw(struct fleet_top *t)
{
	struct fyai_buf out = { 0 }, cell;
	int cols = t->cols_n, name_w = 4, list_rows, detail_rows = 6, used = 0;
	size_t i, waiting = 0;
	struct top_pane *p;
	fy_generic row, q, option;
	const char *name, *line;
	char age[32], what[32], buf[2 * 256 + 2];
	long long n;

	for (i = 0; i < t->count; i++)
		if (fy_equal(fy_get(t->rows[i], "state", fy_invalid), "waiting"))
			waiting++;
	for (i = 0; i < t->shown; i++) {
		name = top_name_into(t->rows[t->visible[i]], buf, sizeof(buf));
		n = top_cols(name, strlen(name));
		if (n > name_w)
			name_w = (int)n;
	}
	if (name_w > cols / 3)
		name_w = cols / 3;
	list_rows = t->rows_n - 4 - detail_rows;
	if (list_rows < 1)
		list_rows = 1;
	if (t->selected < t->top)
		t->top = t->selected;
	if (t->selected >= t->top + (size_t)list_rows)
		t->top = t->selected - (size_t)list_rows + 1;
	/* One synchronized frame: a terminal shows it whole. */
	(void)fyai_buf_append(&out, "\033[?2026h\033[H");
	top_line(&out, "\033[1m", fy_sprintfa(
		"fyai fleet top · %zu sessions · %zu waiting · host %s · "
		"panes %zu/%d%s · %s", t->count, waiting, fyai_term_host_name(t->host),
		t->npanes, t->max_panes, t->auto_panes ? " auto" : "",
		top_filter_names[t->filter]), cols);
	used++;
	top_line(&out, "\033[2m", fy_sprintfa("  %-*s %-8s %-5s %-7s %-10s %s",
		name_w, "SESSION", "STATE", "AGE", "ROLE", "PANE", "WHAT"), cols);
	used++;
	for (i = t->top; i < t->shown && (int)(i - t->top) < list_rows; i++) {
		memset(&cell, 0, sizeof(cell));
		row = t->rows[t->visible[i]];
		name = top_name_into(row, buf, sizeof(buf));
		p = top_pane_of(t, name);
		q = fy_get(row, "question", fy_invalid);
		(void)fyai_buf_append(&cell, top_mark(fy_get(row, "state", "")));
		(void)fyai_buf_append(&cell, " ");
		top_cell(&cell, name, name_w);
		(void)fyai_buf_append(&cell, fy_sprintfa(" %-8s %-5s %-7s ",
			fy_get(row, "state", "?"),
			top_age(fy_get(q, "since", 0LL), age, sizeof(age)),
			fy_get(row, "attached", false) ? "driven" : "-"));
		top_cell(&cell, p ? fy_sprintfa("%s%s", p->view,
			 p->pinned ? "*" : p->manual ? "+" : "") : "-", 10);
		(void)fyai_buf_append(&cell, " ");
		(void)fyai_buf_append(&cell, top_what(row, what, sizeof(what)));
		top_line(&out, i == t->selected ? "\033[7m" :
			 fy_equal(fy_get(row, "state", fy_invalid), "waiting") ?
			 "\033[1m" : NULL, cell.data ? cell.data : "", cols);
		free(cell.data);
		used++;
	}
	if (!t->shown) {
		top_line(&out, "\033[2m", t->count ? "  no session passes the filter" :
			 "  no sessions under the root", cols);
		used++;
	}
	while (used < 2 + list_rows) {
		top_line(&out, NULL, "", cols);
		used++;
	}
	/* The selected session. */
	row = top_selected(t);
	q = fy_get(row, "question", fy_invalid);
	n = 0;
	if (fy_is_valid(row)) {
		top_line(&out, "\033[1m", fy_sprintfa("%s · %s%s%s",
			top_row_name(row), fy_get(row, "state", "?"),
			fy_str_empty(fy_get(row, "title", "")) ? "" : " · ",
			fy_get(row, "title", "")), cols);
		n++;
		if (fy_is_mapping(q)) {
			top_line(&out, NULL, fy_sprintfa("  %s",
				 fy_get(q, "text", "")), cols);
			n++;
			i = 0;
			fy_foreach(option, fy_get(q, "options", fy_seq_empty)) {
				if (n >= detail_rows)
					break;
				/* fy_sprintfa() reads its arguments twice. */
				i++;
				top_line(&out, NULL, fy_sprintfa("    %zu. %s",
					 i, fy_castp(&option, "")), cols);
				n++;
			}
		}
	}
	while (n++ < detail_rows)
		top_line(&out, NULL, "", cols);
	/* The prompt or the message, then the keys. */
	if (t->prompt != TOP_PROMPT_NONE) {
		line = fy_sprintfa("%s %s: %s█",
			t->prompt == TOP_PROMPT_ANSWER ? "answer" :
			t->prompt == TOP_PROMPT_MESSAGE ? "message" : "filter",
			t->prompt == TOP_PROMPT_FILTER ? "sessions" : t->prompt_for,
			t->input);
		top_line(&out, NULL, line, cols);
		top_line(&out, "\033[2m", "Enter sends · Escape cancels", cols);
	} else {
		top_line(&out, NULL, t->message, cols);
		top_line(&out, "\033[2m",
			 "j/k move · n next waiting · Enter join · c watch · "
			 "o question · a answer · m message · I interrupt · "
			 "p pin · x close · A auto · f/ filter · q quit", cols);
	}
	/* A newline after the last row would scroll the screen. */
	if (out.len >= 2 && !memcmp(out.data + out.len - 2, "\r\n", 2))
		out.len -= 2;
	(void)fyai_buf_append(&out, "\033[J\033[?2026l");
	if (out.data)
		top_out(top_ctx(t), out.data, out.len);
	free(out.data);
}

/* ---- keys ---- */

static void top_prompt_open(struct fleet_top *t, enum top_prompt prompt)
{
	fy_generic row = top_selected(t), q;

	if (prompt != TOP_PROMPT_FILTER && fy_is_invalid(row)) {
		top_say(t, "no session is selected");
		return;
	}
	q = fy_get(row, "question", fy_invalid);
	if (prompt == TOP_PROMPT_ANSWER && !fy_is_mapping(q)) {
		top_say(t, "%s has no open question", top_row_name(row));
		return;
	}
	if (prompt == TOP_PROMPT_ANSWER && fy_get(q, "count", 1LL) > 1) {
		top_say(t, "%s asks a set of questions: join it to answer",
			top_row_name(row));
		return;
	}
	t->prompt = prompt;
	t->input[0] = '\0';
	if (prompt == TOP_PROMPT_FILTER)
		snprintf(t->input, sizeof(t->input), "%s", t->text_filter);
	else
		snprintf(t->prompt_for, sizeof(t->prompt_for), "%s",
			 top_row_name(row));
	snprintf(t->prompt_request, sizeof(t->prompt_request), "%s",
		 fy_is_mapping(q) ? fy_get(q, "id", "") : "");
}

static void top_prompt_accept(struct fleet_top *t)
{
	enum top_prompt prompt = t->prompt;
	fy_generic answer;

	t->prompt = TOP_PROMPT_NONE;
	if (prompt == TOP_PROMPT_FILTER) {
		snprintf(t->text_filter, sizeof(t->text_filter), "%s", t->input);
		top_filter_apply(t);
		return;
	}
	if (!t->input[0])
		return;
	if (prompt == TOP_PROMPT_ANSWER) {
		if (fyai_fleet_supervise_answer(top_ctx(t), t->prompt_for,
				"fyai_session_answer", fy_mapping(t->gb,
				"answer", (const char *)t->input,
				"request", (const char *)t->prompt_request),
				t->gb, &answer))
			top_fail(t, "answer");
		else
			top_say(t, "answered %s", t->prompt_for);
	} else {
		if (fyai_fleet_supervise(top_ctx(t), t->prompt_for,
				"fyai_session_send", fy_mapping(t->gb,
				"text", (const char *)t->input,
				"from", "fleet top")))
			top_fail(t, "message");
		else
			top_say(t, "sent to %s", t->prompt_for);
	}
	t->refreshed = 0;
}

static void top_prompt_key(struct fleet_top *t, unsigned char c)
{
	size_t len = strlen(t->input);

	if (c == '\r' || c == '\n') {
		top_prompt_accept(t);
	} else if (c == 27 || c == 3) {
		t->prompt = TOP_PROMPT_NONE;
	} else if (c == 127 || c == 8) {
		/* Back over one character, with its continuation bytes. */
		while (len && ((unsigned char)t->input[len - 1] & 0xc0) == 0x80)
			len--;
		if (len)
			len--;
		t->input[len] = '\0';
	} else if (c == 21) {
		t->input[0] = '\0';
	} else if (c >= 0x20 && len + 1 < sizeof(t->input)) {
		t->input[len] = (char)c;
		t->input[len + 1] = '\0';
	}
}

/* Select the next session that waits, the one that waits longest first. */
static void top_next_waiting(struct fleet_top *t)
{
	struct top_pane *p;
	fy_generic row;
	size_t i, k;

	for (k = 1; k <= t->shown; k++) {
		i = (t->selected + k) % t->shown;
		row = t->rows[t->visible[i]];
		if (!fy_equal(fy_get(row, "state", fy_invalid), "waiting"))
			continue;
		top_select(t, i);
		p = top_pane_of(t, top_row_name(row));
		if (p)
			top_pane_focus(t, p);
		return;
	}
	top_say(t, "no session waits");
}

/* Open a pane of the selected session with @view, or give it the keys. */
static void top_open_selected(struct fleet_top *t, const char *view)
{
	fy_generic row = top_selected(t);
	struct top_pane *p;
	const char *name;

	if (fy_is_invalid(row))
		return;
	name = fy_gb_intern_string(t->gb, top_row_name(row));
	if (strcmp(view, "full") && !top_row_live(row)) {
		top_say(t, "%s is %s: only joining it starts it", name,
			fy_get(row, "state", "?"));
		return;
	}
	p = top_pane_of(t, name);
	if (p && !strcmp(p->view, view)) {
		p->manual = true;
		top_pane_focus(t, p);
		return;
	}
	if (p)
		top_pane_close(t, p);
	p = top_pane_open(t, name, view, true);
	if (p && !strcmp(view, "full"))
		top_pane_focus(t, p);
	t->refreshed = 0;
}

static void top_key(struct fleet_top *t, unsigned char c)
{
	fy_generic row = top_selected(t);
	struct top_pane *p;

	t->message[0] = '\0';
	switch (c) {
	case 'q':
	case 3:
		t->quit = true;
		break;
	case 'j':
		if (t->selected + 1 < t->shown)
			top_select(t, t->selected + 1);
		break;
	case 'k':
		if (t->selected)
			top_select(t, t->selected - 1);
		break;
	case 'g':
		top_select(t, 0);
		break;
	case 'G':
		if (t->shown)
			top_select(t, t->shown - 1);
		break;
	case 'n':
		top_next_waiting(t);
		break;
	case '\r':
	case '\n':
		top_open_selected(t, "full");
		break;
	case 'c':
		top_open_selected(t, "compact");
		break;
	case 'o':
		top_open_selected(t, "question");
		break;
	case 'a':
		top_prompt_open(t, TOP_PROMPT_ANSWER);
		break;
	case 'm':
		top_prompt_open(t, TOP_PROMPT_MESSAGE);
		break;
	case '/':
		top_prompt_open(t, TOP_PROMPT_FILTER);
		break;
	case 'I':
		if (fy_is_invalid(row))
			break;
		if (fyai_fleet_supervise(top_ctx(t), top_row_name(row),
					 "fyai_session_interrupt", fy_map_empty))
			top_fail(t, "interrupt");
		else
			top_say(t, "interrupted %s", top_row_name(row));
		break;
	case 'p':
		if (fy_is_invalid(row))
			break;
		p = top_pane_of(t, top_row_name(row));
		if (!p && t->host != FYAI_TERM_HOST_NONE)
			p = top_pane_open(t, fy_gb_intern_string(t->gb,
				top_row_name(row)), top_wanted(row) ?
				top_wanted(row) : "compact", true);
		if (p) {
			p->pinned = !p->pinned;
			top_say(t, "%s %s", p->name, p->pinned ? "pinned" :
				"unpinned");
		}
		break;
	case 'x':
		if (fy_is_invalid(row))
			break;
		p = top_pane_of(t, top_row_name(row));
		if (p) {
			if (!p->manual && !p->pinned)
				top_dismiss(t, top_row_key(row));
			top_pane_close(t, p);
		}
		break;
	case 'A':
		t->auto_panes = !t->auto_panes;
		top_say(t, "automatic panes %s", t->auto_panes ? "on" : "off");
		break;
	case 'f':
		t->filter = (t->filter + 1) % TOP_FILTER_COUNT;
		top_filter_apply(t);
		break;
	case 'r':
		t->refreshed = 0;
		break;
	default:
		break;
	}
}

/* Read the keys that wait, with the arrows of an escape sequence. */
static void top_input(struct fleet_top *t)
{
	unsigned char buf[256];
	ssize_t n, i;

	n = read(STDIN_FILENO, buf, sizeof(buf));
	if (n <= 0) {
		if (!n || (errno != EINTR && errno != EAGAIN))
			t->quit = true;
		return;
	}
	for (i = 0; i < n; i++) {
		if (t->escape_len) {
			if (t->escape_len < sizeof(t->escape))
				t->escape[t->escape_len++] = (char)buf[i];
			if (t->escape_len == 2 && buf[i] != '[' && buf[i] != 'O') {
				/* Escape and a key: the escape alone. */
				t->escape_len = 0;
				if (t->prompt != TOP_PROMPT_NONE)
					t->prompt = TOP_PROMPT_NONE;
				else
					t->quit = true;
				i--;
				continue;
			}
			if (t->escape_len > 2 && buf[i] >= 0x40 && buf[i] <= 0x7e) {
				if (t->prompt == TOP_PROMPT_NONE && buf[i] == 'A')
					top_key(t, 'k');
				else if (t->prompt == TOP_PROMPT_NONE && buf[i] == 'B')
					top_key(t, 'j');
				t->escape_len = 0;
			}
			continue;
		}
		if (buf[i] == 27) {
			t->escape[0] = 27;
			t->escape_len = 1;
			continue;
		}
		if (t->prompt != TOP_PROMPT_NONE)
			top_prompt_key(t, buf[i]);
		else
			top_key(t, buf[i]);
	}
	/* An escape that nothing followed is the key itself. */
	if (t->escape_len == 1) {
		t->escape_len = 0;
		if (t->prompt != TOP_PROMPT_NONE)
			t->prompt = TOP_PROMPT_NONE;
		else
			t->quit = true;
	}
}

/* ---- the command ---- */

/* The host that @name asks for, or the one that the terminal offers. */
static int top_host_pick(struct fleet_top *t, const char *name)
{
	if (!name || !strcmp(name, "auto")) {
		t->host = t->tiles ? FYAI_TERM_HOST_TILES : fyai_term_host_detect();
		return 0;
	}
	if (fyai_term_host_parse(name, &t->host)) {
		fyai_error(top_ctx(t), "fleet top: the host is auto, rex, tmux, "
			   "tiles or none");
		return -1;
	}
	if (t->host == FYAI_TERM_HOST_TILES && !t->tiles) {
		fyai_error(top_ctx(t), "fleet top: the host tiles needs --tiles, the "
			   "session whose tiles are the panes; `/fleet top` in "
			   "a session gives it");
		return -1;
	}
	return 0;
}

/* `/fleet top` in a session: the overview in a tile of this session. */
static int top_in_session(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	struct fyai_buf args = { 0 };
	const char *self;
	int rc = -1;

	fyai_error_check(ctx, ctx->turn->background, out,
			 "fleet top: this session does not run at a worker; "
			 "a session on a terminal does");
	self = fyai_fleet_name_full(ctx, call->gb, fyai_ctx_branch(ctx));
	if (!self)
		goto out;
	rc = fyai_buf_append(&args, "fleet top --host tiles --tiles ") ||
	     fyai_shell_quote(&args, self);
	fyai_error_check(ctx, !rc, out, "fleet top: cannot make the command");
	rc = fyai_fleet_tile(ctx, args.data, "fleet top", false, true, NULL);
	fyai_error_check(ctx, !rc, out, "fleet top: the tile could not start");
	*result = fy_mapping(call->gb, "name", self);
out:
	free(args.data);
	return rc ? -1 : 0;
}

static void top_free(struct fleet_top *t)
{
	size_t i;

	if (t->keys)
		fyai_event_source_remove(t->keys);
	fyai_fleet_stream_close(t->stream);

	for (i = 0; i < t->npanes; i++) {
		free(t->panes[i].name);
		free(t->panes[i].id);
	}
	for (i = 0; i < t->ndismissed; i++)
		free(t->dismissed[i]);
	free(t->rows);
	free(t->visible);
	if (t->gb)
		fy_generic_builder_destroy(t->gb);
}

/* An event of the fleet: draw again. */
static void top_stream_event(void *data, fy_generic event)
{
	struct fleet_top *t = data;

	(void)event;
	t->changed = true;
}

/* A key woke the wait of the overview; top_keys_ready() says so again. */
static enum fyai_event_action top_stdin(const struct fyai_event *ev)
{
	(void)ev;
	return FYAIEA_CONTINUE;
}

/* Whether a key waits in the terminal: ask the terminal itself. */
static bool top_keys_ready(void)
{
	struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };

	return poll(&pfd, 1, 0) > 0;
}

int fyai_cmd_fleet_top(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic top = fy_get(fy_get(ctx->cfg->config_doc, "fleet", fy_invalid),
				"top", fy_invalid);
	struct top_signals ts;
	struct fleet_top t;
	long long max;
	ssize_t n;
	size_t i;
	int64_t wait;
	int rc = -1;

	if (call->surface == FYAI_CMD_SESSION)
		return top_in_session(call, result);
	memset(&t, 0, sizeof(t));
	t.ctx = ctx;
	t.tiles = fyai_cmd_arg_str(call, "tiles");
	t.auto_panes = fy_get(call->args, "auto", (_Bool)fy_get(top, "auto", true));
	max = fy_get(call->args, "max_panes",
		     fy_get(top, "max_panes", (long long)TOP_PANES_DEFAULT));
	t.hold_ms = fy_get(top, "hold_ms", (long long)TOP_HOLD_MS);
	if (t.hold_ms < 0)
		t.hold_ms = 0;
	t.max_panes = max < 0 ? 0 : max > TOP_PANES_MAX ? TOP_PANES_MAX : (int)max;
	fyai_error_check(ctx, isatty(STDIN_FILENO) && isatty(STDOUT_FILENO), err,
			 "fleet top: the overview needs a terminal; `fleet list` "
			 "lists the fleet");
	if (top_host_pick(&t, fyai_cmd_arg_str(call, "host") ?
			  fyai_cmd_arg_str(call, "host") :
			  fy_get(top, "host", "auto")))
		goto err;
	n = fyai_host_executable_path(t.exe, sizeof(t.exe) - 1);
	fyai_error_check(ctx, n > 0, err, "fleet top: cannot find the program of fyai");
	t.exe[n] = '\0';
	fyai_error_check(ctx, getcwd(t.cwd, sizeof(t.cwd)), err,
			 "fleet top: cannot read the current directory");
	/* The fleet must list before the overview takes the screen: a directory
	 * that no root holds says so on the terminal. */
	t.stream = fyai_fleet_stream_open(ctx, top_stream_event, &t);
	if (!t.stream)
		goto err;
	t.refreshed = top_now();
	top_signals_take(&ts);
	fyai_error_check(ctx, !top_term_enter(&t), out,
			 "fleet top: cannot take the terminal");
	top_refresh(&t);
	top_select(&t, 0);
	while (!t.quit && !top_stopped) {
		if (top_resized) {
			top_resized = 0;
			top_term_size(&t);
		}
		wait = fyai_fleet_stream_service(t.stream);
		/* A change redraws at once; the ages of the rows, each second. */
		if (t.changed || top_now() - t.refreshed >= TOP_REFRESH_MS) {
			top_refresh(&t);
			if (top_now() - t.alive_checked >= TOP_ALIVE_MS)
				top_alive(&t);
			top_policy(&t);
		}
		top_draw(&t);
		if (wait > TOP_REFRESH_MS - (top_now() - t.refreshed))
			wait = TOP_REFRESH_MS - (top_now() - t.refreshed);
		/*
		 * The keys wake only this wait. A request to a server steps the
		 * loop too, and the overview loses a key that the request
		 * reads: read the keys below, from the terminal, whoever woke.
		 */
		if (!t.changed && !top_keys_ready()) {
			if (fyai_event_add_fd(fyai_ctx_loop(ctx), STDIN_FILENO,
					      FYAIEV_READ, top_stdin, &t, &t.keys))
				break;
			n = fyai_event_loop_step(fyai_ctx_loop(ctx),
						 wait < 0 ? 0 : wait);
			fyai_event_source_remove(t.keys);
			t.keys = NULL;
			if (n < 0 && errno != EINTR)
				break;
		}
		if (top_keys_ready())
			top_input(&t);
	}
	/* The panes of the policy go with the overview; the user's stay. */
	for (i = t.npanes; i-- > 0; )
		if (!t.panes[i].pinned && !t.panes[i].manual)
			top_pane_close(&t, &t.panes[i]);
	top_term_leave(&t);
	*result = fy_mapping(call->gb, "host", fyai_term_host_name(t.host));
	rc = 0;
out:
	top_term_leave(&t);
	top_signals_give(&ts);
err:
	top_free(&t);
	return rc;
}
