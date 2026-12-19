/* SPDX-License-Identifier: MIT */
/*
 * session call: show the group of a call of a branch in full.
 *
 * The transcript cuts the output of a call to a few rows. A double click on
 * the title of a call (src/front/fyai_ui.c) runs this command in a pane of the
 * terminal host. The command finds the call by its call_id in the turns of the
 * branch that -b names. It draws every call of the group (the calls of one
 * response that run in parallel, or the call alone) with its command or arguments as given and
 * its output without a limit, then the diff of the exchange. The calls of a
 * group cannot be told apart, nor can their changes.
 *
 * call_draw() draws the call at a width. On a terminal the command runs a
 * pager on the alternate screen: it draws the call again on each resize and
 * scrolls in both directions. Without a terminal it draws once to the output
 * and exits.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_auth_util.h"
#include "fyai_branch.h"
#include "fyai_buf.h"
#include "fyai_call_pane.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"
#include "fyai_display.h"
#include "fyai_sink.h"
#include "fyai_tools.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_DISPLAY

/* The widest draw of a call, in columns. */
#define CALL_WIDTH_MAX	16384

/* Columns that a row needs besides its text: margin, marks, line numbers. */
#define CALL_MARGIN	16

/* How often the pager polls the size of the terminal, in ms. */
#define CALL_TICK_MS	100

static volatile sig_atomic_t call_resized, call_stopped;

static void call_on_winch(int sig)
{
	(void)sig;
	call_resized = 1;
}

static void call_on_term(int sig)
{
	(void)sig;
	call_stopped = 1;
}

/* Copy the diffs that the exchange stored for the group of the call @id.
 * Rendering can reset the builder that the lookup used. The list ends with
 * NULL. */
static char **call_diffs(fy_generic outputs, const char *id)
{
	fy_generic out, md, frag, call, frags, calls;
	bool mine;
	char **list = NULL, **grown;
	size_t n = 0, start, end, len;
	const char *text;

	fy_foreach(out, outputs) {
		md = fy_get(out, "markdown", fy_invalid);
		text = fy_castp(&md, "");
		len = strlen(text);
		frags = fy_get(out, "fragments", fy_seq_empty);
		fy_foreach(frag, frags) {
			if (strcmp(fy_get(frag, "kind", ""), "tool_text") ||
			    strcmp(fy_get(frag, "tool", ""), "diff"))
				continue;
			start = fy_get(frag, "start", (size_t)0);
			end = fy_get(frag, "end", (size_t)0);
			if (start >= end || end > len)
				continue;
			/* Only the diff of the group that holds the call. */
			mine = false;
			calls = fy_get(frag, "calls", fy_seq_empty);
			fy_foreach(call, calls)
				mine = mine || !strcmp(fy_castp(&call, ""), id);
			if (!mine)
				continue;
			grown = realloc(list, (n + 2) * sizeof(*list));
			if (!grown)
				break;
			list = grown;
			list[n] = strndup(text + start, end - start);
			list[++n] = NULL;
		}
	}
	return list;
}

/*
 * Return in *@needp the width that draws the call without cutting a row, and
 * at least @base. It is the longest row of the arguments, the output and the
 * diffs, plus CALL_MARGIN.
 */
static int call_need(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *id, int base, size_t *needp)
{
	fy_generic calls, outs, outputs;
	char **diffs;
	size_t i, w, need = 0;
	bool done;

	if (!fyai_call_group(ctx, gb, id, &calls, &outs, &outputs,
			   &done)) {
		fyai_error(ctx, "session call: the branch %s has no call '%s'",
			   fyai_ctx_branch(ctx), id);
		return -1;
	}
	diffs = call_diffs(outputs, id);
	for (i = 0; i < fy_len(calls); i++) {
		w = fyai_generic_text_width(fyai_tool_call_args(ctx,
					fy_get_at(calls, i)));
		if (w > need)
			need = w;
		w = fyai_generic_text_width(fy_get_at(outs, i));
		if (w > need)
			need = w;
	}
	for (i = 0; diffs && diffs[i]; i++) {
		if (fyai_text_width(diffs[i]) > need)
			need = fyai_text_width(diffs[i]);
		free(diffs[i]);
	}
	free(diffs);
	need += CALL_MARGIN;
	if (need > CALL_WIDTH_MAX)
		need = CALL_WIDTH_MAX;
	*needp = (size_t)base > need ? (size_t)base : need;
	return 0;
}

/* Draw the call and its diffs through the current sink of @ctx. */
static int call_present(struct fyai_ctx *ctx, const char *id,
			struct fy_generic_builder *gb)
{
	fy_generic calls, outs, out, outputs;
	const char *saved_detail = ctx->cfg->tool_detail;
	char **diffs;
	size_t i;
	bool done;

	if (!fyai_call_group(ctx, gb, id, &calls, &outs, &outputs,
			   &done)) {
		fyai_error(ctx, "session call: the branch %s has no call '%s'",
			   fyai_ctx_branch(ctx), id);
		return -1;
	}
	diffs = call_diffs(outputs, id);
	/* Show the command, the output and the diff in full. */
	ctx->cfg->tool_detail = "full";
	for (i = 0; i < fy_len(calls); i++) {
		out = fy_get_at(outs, i);
		fyai_render_tool_exchange(ctx, fy_get_at(calls, i),
					  fy_is_null(out) ? fy_value(gb, "") :
					  out, true);
	}
	/* Draw the diff of the group after its calls. */
	for (i = 0; diffs && diffs[i]; i++) {
		(void)fyai_display_recorded_diff(ctx, diffs[i],
						 strlen(diffs[i]));
		free(diffs[i]);
	}
	free(diffs);
	ctx->cfg->tool_detail = saved_detail;
	if (!done)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_TRANSCRIPT,
				      "\nno result yet\n", 15);
	return 0;
}

/* Draw the call at @width columns or wider into *@textp. The caller frees it. */
static int call_draw(struct fyai_ctx *ctx, const char *id,
		     struct fy_generic_builder *gb, int width, bool no_title,
		     char **textp, size_t *lenp)
{
	char *nl;
	struct fyai_sink *saved = ctx->out->sink;
	int saved_width = ctx->cfg->render_width;
	size_t need;
	FILE *fp;
	int rc;

	*textp = NULL;
	*lenp = 0;
	if (call_need(ctx, gb, id, width, &need))
		return -1;
	fp = open_memstream(textp, lenp);
	if (!fp)
		return -1;
	/* The sink takes its width when it is created. */
	ctx->cfg->render_width = (int)need;
	ctx->out->sink = fyai_sink_create_render(ctx, fp);
	if (!ctx->out->sink) {
		ctx->cfg->render_width = saved_width;
		ctx->out->sink = saved;
		(void)fclose(fp);
		free(*textp);
		*textp = NULL;
		return -1;
	}
	rc = call_present(ctx, id, gb);
	fyai_sink_destroy(ctx->out->sink);
	ctx->out->sink = saved;
	ctx->cfg->render_width = saved_width;
	(void)fclose(fp);
	if (rc) {
		free(*textp);
		*textp = NULL;
		*lenp = 0;
	} else if (no_title && *textp && (nl = strchr(*textp, '\n'))) {
		/* The pane shows the title: drop the first row. */
		*lenp -= (size_t)(nl + 1 - *textp);
		memmove(*textp, nl + 1, *lenp + 1);
	}
	return rc;
}

struct call_pager {
	struct fyai_ctx *ctx;
	struct fy_generic_builder *gb;
	const char *id;
	bool no_title;		/* leave out the title row */
	char *text;
	size_t len;
	char **row;
	size_t nrows;
	size_t top, left, wide;	/* first row, first column, widest row */
	int rows_n, cols_n;
	bool inband;		/* the terminal sends size reports */
	char in[128];		/* input that ends in a partial escape sequence */
	size_t nin;
};

static struct fyai_ctx *call_pager_ctx(const struct call_pager *p)
{
	return p->ctx;
}

/* Draw the call at the width of the terminal and index its rows. */
static int call_pager_render(struct call_pager *p)
{
	struct fyai_ctx *ctx;
	size_t i, w;

	free(p->row);
	free(p->text);
	p->row = NULL;
	p->text = NULL;
	p->nrows = p->wide = 0;
	ctx = call_pager_ctx(p);
	if (call_draw(ctx, p->id, p->gb, p->cols_n, p->no_title, &p->text,
		      &p->len) ||
	    fyai_text_rows(p->text, &p->row, &p->nrows))
		return -1;
	for (i = 0; i < p->nrows; i++) {
		w = fyai_ansi_text_width(p->row[i]);
		if (w > p->wide)
			p->wide = w;
	}
	return 0;
}

static void call_pager_clamp(struct call_pager *p)
{
	size_t room = (size_t)p->rows_n;
	size_t max = p->nrows > room ? p->nrows - room : 0;
	size_t wmax = p->wide > (size_t)p->cols_n ?
		      p->wide - (size_t)p->cols_n : 0;

	if (p->top > max)
		p->top = max;
	if (p->left > wmax)
		p->left = wmax;
}

static void call_pager_paint(struct call_pager *p)
{
	struct fyai_ctx *ctx = call_pager_ctx(p);
	struct fyai_buf out = { 0 };
	size_t i, at;

	(void)fyai_buf_append(&out, "\033[H");
	for (i = 0; i < (size_t)p->rows_n; i++) {
		at = p->top + i;
		if (at < p->nrows)
			fyai_ansi_slice(&out, p->row[at], p->left,
					(size_t)p->cols_n);
		(void)fyai_buf_append(&out, "\033[0m\033[K");
		if (i + 1 < (size_t)p->rows_n)
			(void)fyai_buf_append(&out, "\r\n");
	}
	if (out.data)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE,
				      out.data, out.len);
	fyai_sink_flush(ctx->out->sink);
	free(out.data);
}

/*
 * Parse an in-band size report (DEC mode 2048): CSI 48 ; rows ; cols ; height
 * ; width t. It replaces SIGWINCH and size polling, and it reaches the program
 * through a multiplexer or a remote shell where no signal does. Return the
 * bytes consumed, or 0 when @buf holds no report.
 */
static size_t call_pager_report(struct call_pager *p, const char *buf, size_t n)
{
	int rows = 0, cols = 0;
	size_t i = 0;

	if (n < 6 || buf[0] != 27 || buf[1] != '[' || buf[2] != '4' ||
	    buf[3] != '8' || buf[4] != ';')
		return 0;
	for (i = 5; i < n && buf[i] >= '0' && buf[i] <= '9'; i++)
		rows = rows * 10 + (buf[i] - '0');
	if (i >= n || buf[i] != ';')
		return 0;
	for (i++; i < n && buf[i] >= '0' && buf[i] <= '9'; i++)
		cols = cols * 10 + (buf[i] - '0');
	for (; i < n && buf[i] != 't'; i++)
		if (buf[i] != ';' && (buf[i] < '0' || buf[i] > '9'))
			return 0;
	if (i >= n || rows <= 0 || cols <= 0)
		return 0;
	p->rows_n = rows;
	p->cols_n = cols;
	p->inband = true;
	return i + 1;
}

/* Copy the whole call, as plain text, to the clipboard of the terminal with
 * OSC 52. A tile of fyai passes it on to the terminal of the session. */
static void call_pager_copy(struct call_pager *p)
{
	struct fyai_ctx *ctx = call_pager_ctx(p);
	struct fyai_buf text = { 0 }, seq = { 0 };
	char *b64;
	size_t i;

	for (i = 0; i < p->nrows; i++) {
		fyai_ansi_strip(&text, p->row[i]);
		(void)fyai_buf_append(&text, "\n");
	}
	b64 = text.data ? fyai_base64_encode((const unsigned char *)text.data,
					     text.len) : NULL;
	if (b64 && !fyai_buf_append(&seq, "\033]52;c;") &&
	    !fyai_buf_append(&seq, b64) && !fyai_buf_append(&seq, "\a")) {
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE,
				      seq.data, seq.len);
		fyai_sink_flush(ctx->out->sink);
	}
	free(b64);
	free(text.data);
	free(seq.data);
}

/* Act on the key in @buf of @n bytes. Return false to close the pane. */
static bool call_pager_key(struct call_pager *p, const char *buf, size_t n)
{
	size_t took = call_pager_report(p, buf, n);
	size_t page = p->rows_n > 1 ? (size_t)p->rows_n - 1 : 1;

	if (took)
		return true;
	/* Only q and Ctrl-C close the pager: a stray escape byte must not. */
	if (n == 1 && (buf[0] == 'q' || buf[0] == 3))
		return false;
	if (n == 1 && (buf[0] == 'j' || buf[0] == '\r' || buf[0] == '\n'))
		p->top++;
	else if (n == 1 && buf[0] == 'k')
		p->top = p->top ? p->top - 1 : 0;
	else if (n == 1 && (buf[0] == ' ' || buf[0] == 'f'))
		p->top += page;
	else if (n == 1 && buf[0] == 'b')
		p->top = p->top > page ? p->top - page : 0;
	else if (n == 1 && buf[0] == 'h')
		p->left = p->left > 8 ? p->left - 8 : 0;
	else if (n == 1 && buf[0] == 'l')
		p->left += 8;
	else if (n == 1 && buf[0] == '0')
		p->left = 0;
	else if (n == 1 && buf[0] == '$')
		p->left = p->wide;
	else if (n == 1 && buf[0] == 'y')
		call_pager_copy(p);
	else if (n == 1 && buf[0] == 'g')
		p->top = 0;
	else if (n == 1 && buf[0] == 'G')
		p->top = p->nrows;
	else if (n >= 3 && buf[0] == 27 && buf[1] == '[') {
		switch (buf[2]) {
		case 'A': p->top = p->top ? p->top - 1 : 0; break;
		case 'B': p->top++; break;
		case 'H': p->top = 0; break;
		case 'F': p->top = p->nrows; break;
		case 'C': p->left += 8; break;
		case 'D': p->left = p->left > 8 ? p->left - 8 : 0; break;
		case '5': p->top = p->top > page ? p->top - page : 0; break;
		case '6': p->top += page; break;
		default: break;
		}
	}
	call_pager_clamp(p);
	return true;
}

/* Handle the SGR mouse report in @seq: CSI < button ; col ; row M|m. Buttons
 * 64 and 65 are the wheel. */
static void call_pager_mouse(struct call_pager *p, const char *seq)
{
	int button = atoi(seq + 3);

	if (button == 64)
		p->top = p->top > 3 ? p->top - 3 : 0;
	else if (button == 65)
		p->top += 3;
	call_pager_clamp(p);
}

/*
 * Act on the input @buf of @n bytes. Reads can split an escape sequence, so
 * keep a partial one until the rest arrives. Plain bytes are keys, a complete
 * sequence is one key, and an escape sequence that the pager does not know is
 * dropped. Return false to close the pager.
 */
static bool call_pager_keys(struct call_pager *p, const char *buf, size_t n)
{
	size_t i, len;

	if (n > sizeof(p->in) - p->nin)
		n = sizeof(p->in) - p->nin;
	memcpy(p->in + p->nin, buf, n);
	p->nin += n;
	while (p->nin) {
		if (p->in[0] != 27) {
			if (!call_pager_key(p, p->in, 1))
				return false;
			len = 1;
		} else if (p->nin < 2) {
			break;
		} else if (p->in[1] != '[') {
			len = 2;
		} else {
			/* A CSI ends at a byte of 0x40 to 0x7e. */
			for (i = 2; i < p->nin &&
			     (p->in[i] < 0x40 || p->in[i] > 0x7e); i++)
				;
			if (i >= p->nin)
				break;
			len = i + 1;
			/* The old mouse form has three bytes after the M. */
			if (i == 2 && p->in[2] == 'M')
				len = 6;
			if (len > p->nin)
				break;
			if (p->in[2] == '<')
				call_pager_mouse(p, p->in);
			else if (p->in[2] != 'M' && !call_pager_key(p, p->in, len))
				return false;
		}
		memmove(p->in, p->in + len, p->nin - len);
		p->nin -= len;
	}
	/* A sequence that never ends must not fill the buffer. */
	if (p->nin == sizeof(p->in))
		p->nin = 0;
	return true;
}

/* Run the pager on the alternate screen until the user closes it. */
static int call_pager(struct fyai_ctx *ctx, const char *id,
		      struct fy_generic_builder *gb, bool no_title)
{
	struct call_pager p = { .ctx = ctx, .gb = gb, .id = id,
				.no_title = no_title };
	struct sigaction sa, owinch, oterm, ohup;
	struct termios saved, raw;
	sigset_t unblock, omask;
	struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
	char buf[64];
	ssize_t n;
	int rc = 0, rows, cols;

	if (tcgetattr(STDIN_FILENO, &saved))
		return -1;
	raw = saved;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
	raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw))
		return -1;
	call_resized = call_stopped = 0;
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = call_on_winch;
	(void)sigaction(SIGWINCH, &sa, &owinch);
	sa.sa_handler = call_on_term;
	(void)sigaction(SIGTERM, &sa, &oterm);
	(void)sigaction(SIGHUP, &sa, &ohup);
	sigemptyset(&unblock);
	sigaddset(&unblock, SIGWINCH);
	sigaddset(&unblock, SIGTERM);
	sigaddset(&unblock, SIGHUP);
	(void)sigprocmask(SIG_UNBLOCK, &unblock, &omask);

	fyai_term_size(&p.rows_n, &p.cols_n);
	rc = call_pager_render(&p);
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE,
			      "\033[?1049h\033[?25l\033[?2048h\033[?1000h\033[?1006h", 38);
	fyai_sink_flush(ctx->out->sink);
	while (!rc && !call_stopped) {
		call_pager_clamp(&p);
		call_pager_paint(&p);
		rows = p.rows_n;
		cols = p.cols_n;
		pfd.revents = 0;
		n = poll(&pfd, 1, CALL_TICK_MS);
		if (n < 0) {
			if (errno != EINTR) {
				rc = -1;
				break;
			}
		} else if (!n) {
			/* An escape byte that nothing followed is the Escape key. */
			if (p.nin == 1 && p.in[0] == 27)
				break;
		} else if ((n = read(STDIN_FILENO, buf, sizeof(buf))) > 0) {
			if (!call_pager_keys(&p, buf, (size_t)n))
				break;
		} else if (n == 0) {
			break;
		}
		/* SIGWINCH can reach another thread, so read the size at each
		 * wake. Size reports from the terminal replace the read. */
		if (!p.inband || call_resized)
			fyai_term_size(&p.rows_n, &p.cols_n);
		if (call_resized || rows != p.rows_n || cols != p.cols_n) {
			call_resized = 0;
			rc = call_pager_render(&p);
		}
	}
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE,
			      "\033[?1006l\033[?1000l\033[?2048l\033[?25h\033[?1049l", 38);
	fyai_sink_flush(ctx->out->sink);
	(void)tcsetattr(STDIN_FILENO, TCSANOW, &saved);
	(void)sigprocmask(SIG_SETMASK, &omask, NULL);
	(void)sigaction(SIGWINCH, &owinch, NULL);
	(void)sigaction(SIGTERM, &oterm, NULL);
	(void)sigaction(SIGHUP, &ohup, NULL);
	free(p.row);
	free(p.text);
	return rc;
}

int fyai_cmd_session_call(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *id = fyai_cmd_arg_str(call, "call");
	bool no_title = fyai_cmd_arg_bool(call, "no-title");
	int width = ctx->cfg->render_width, rows, cols;
	char *text;
	size_t len;

	(void)result;
	if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO))
		return call_pager(ctx, id, call->gb, no_title);
	/* Without a terminal, draw once, as wide as the longest row. */
	fyai_term_size(&rows, &cols);
	if (width <= 0)
		width = cols;
	if (call_draw(ctx, id, call->gb, width, no_title, &text, &len))
		return -1;
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, text, len);
	fyai_sink_flush(ctx->out->sink);
	free(text);
	return 0;
}
