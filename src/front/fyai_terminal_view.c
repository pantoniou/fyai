/*
 * fyai_terminal_view.c - the terminal state of one command
 *
 * The process that reads the output of a command owns this. It keeps a line
 * log and an interpreted screen at the same time. Refer to
 * fyai_terminal_view.h for the reason.
 *
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_TOOLS
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libfyvterm.h>
#include "fyai_diag.h"
#include "fyai.h"
#include <libfypalette.h>
#include "fyai_markdown.h"
#include "fyai_ui.h"
#include <libfytimui.h>
#include "fyai_terminal_view.h"
#include "utils.h"
#include "fyai_shell_capture.h"

/* A row saved after it scrolls off the top of the screen. */
struct tty_history_row {
	int cols;
	struct fyvt_screen_cell cells[];
};

/* The escape-sequence reader of the line log. */
enum tty_scan {
	TTYSC_TEXT,
	TTYSC_ESC,		/* after ESC */
	TTYSC_CSI,		/* after ESC [ */
	TTYSC_STR,		/* OSC, DCS, APC or PM, until ST or BEL */
	TTYSC_STR_ESC,		/* after ESC inside a string */
	TTYSC_SKIP,		/* one byte of a two-byte escape */
};

/*
 * What the program writes to its terminal. Only LINE leaves the output as
 * lines. A leave of the alternate buffer makes ALT_EXITED: the primary screen
 * is empty, so a read takes the log. A program can enter the buffer again.
 * The view never returns to LINE or SCREEN, and the state is compared for
 * equality.
 */
enum tty_screen_mode {
	TTYSCR_LINE,		/* lines of text */
	TTYSCR_SCREEN,		/* the program addresses the screen */
	TTYSCR_ALT_ACTIVE,	/* the alternate buffer is the screen */
	TTYSCR_ALT_EXITED,	/* the program left the alternate buffer */
};

struct fyai_terminal_view {
	struct fyai_ctx *ctx;
	struct fyvt *vt;
	struct fyvt_screen *screen;
	struct fyai_buf sb;	/* rows that left the top of the screen */
	struct fyai_buf copy;	/* a clipboard set (OSC 52) that is arriving */
	char copy_buf[1024];	/* the decode buffer of the emulator */
	/* Scrollback rows. The view owns each row in this ring buffer. */
	struct tty_history_row **hist;
	int hist_max;
	int hist_head;
	int hist_count;
	int scroll;			/* rows shown above the live screen */
	struct fyai_buf log;	/* the line log, sequences removed */
	size_t log_line;		/* where the line being written begins */
	size_t log_read;		/* how much of the log was read */
	size_t max_bytes;		/* retained text, 0 = no limit */
	size_t raw_bytes;
	shell_output_fn line_cb;
	void *line_data;
	fyai_terminal_reply_fn reply_cb;
	void *reply_data;
	size_t line_sent;		/* how much of the log was reported */
	enum tty_scan scan;
	bool pending_cr;		/* a carriage return waiting for its byte */
	char csi[32];			/* the parameters of the sequence */
	size_t csi_len;
	int rows;
	int cols;
	/* Rows and cursor state needed for the next surface repaint. */
	int damage_first;
	int damage_last;
	int cursor_row;
	int cursor_col;
	bool cursor_visible;
	int mouse;		/* FYVT_PROP_MOUSE_*: what the program asked for */
	bool cursor_moved;	/* a paint must place the cursor again */
	enum tty_screen_mode mode;
	/*
	 * The program entered the alternate buffer at least one time. A leave
	 * with no entry before it makes ALT_EXITED, so this is not derived
	 * from the state.
	 */
	bool alt_screen_used;
	bool binary;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_terminal_view_ctx(const struct fyai_terminal_view *o)
{
	return o->ctx;
}

/* Make a bare line feed advance to the next line's first column. */
void fyai_terminal_view_cooked(struct fyai_terminal_view *view, bool cooked)
{
	static const char set[] = "\x1b[20h";
	static const char reset[] = "\x1b[20l";

	if (!view)
		return;
	fyai_terminal_view_feed(view, cooked ? set : reset,
				(cooked ? sizeof(set) : sizeof(reset)) - 1);
	/* These bytes are ours, not the program's: it wrote nothing yet. */
	view->raw_bytes = 0;
}

void fyai_terminal_view_damage_all(struct fyai_terminal_view *view);

/* Remember that rows [@first, @last] must be painted again. */
static void tty_damage(struct fyai_terminal_view *view, int first, int last)
{
	if (first < 0)
		first = 0;
	if (last >= view->rows)
		last = view->rows - 1;
	if (first > last)
		return;
	if (view->damage_first > view->damage_last) {
		view->damage_first = first;
		view->damage_last = last;
		return;
	}
	if (first < view->damage_first)
		view->damage_first = first;
	if (last > view->damage_last)
		view->damage_last = last;
}

/* Encode one code point. @out holds at least 4 bytes. */
static size_t tty_put_utf8(char *out, uint32_t cp)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xe0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		out[2] = (char)(0x80 | (cp & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
	out[3] = (char)(0x80 | (cp & 0x3f));
	return 4;
}

/* Append a row as text, preserving combining and double-width characters. */
static int tty_append_cells(struct fyai_buf *out,
			    const struct fyvt_screen_cell *cells, int cols)
{
	char utf8[4];
	size_t n;
	int col, last, i;
	int rc;

	last = -1;
	for (col = 0; col < cols; col++)
		if (cells[col].chars[0])
			last = col;

	for (col = 0; col <= last; col++) {
		if (!cells[col].chars[0]) {
			rc = fyai_buf_append_data(out, " ", 1);
			if (rc)
				return -1;
			continue;
		}
		for (i = 0; i < FYVT_MAX_CHARS_PER_CELL; i++) {
			if (!cells[col].chars[i])
				break;
			n = tty_put_utf8(utf8, cells[col].chars[i]);
			rc = fyai_buf_append_data(out, utf8, n);
			if (rc)
				return -1;
		}
		if (cells[col].width > 1)
			col += cells[col].width - 1;
	}
	return 0;
}

/* Return the nearest nonempty row at or above the cursor. */
char *fyai_terminal_view_last_line(const struct fyai_terminal_view *view)
{
	struct fyai_buf buf = {};
	struct fyvt_screen_cell *cells;
	struct fyvt_pos pos;
	char *line;
	int row, col;

	if (!view || view->cols <= 0)
		return NULL;
	cells = calloc((size_t)view->cols, sizeof(*cells));
	if (!cells)
		return NULL;

	for (row = view->cursor_row; row >= 0; row--) {
		for (col = 0; col < view->cols; col++) {
			pos.row = row;
			pos.col = col;
			fyvt_screen_get_cell(view->screen, pos, &cells[col]);
		}
		if (tty_append_cells(&buf, cells, view->cols))
			break;
		if (buf.len)
			break;
	}
	free(cells);
	line = buf.len ? buf.data : NULL;
	if (!line)
		free(buf.data);
	return line;
}

/* Bound retained text by dropping old complete lines. */
static size_t tty_compact(struct fyai_buf *buf, size_t max_bytes)
{
	size_t drop, keep;
	char *nl;

	if (!max_bytes || !buf->data || buf->len <= max_bytes * 2)
		return 0;

	nl = memchr(buf->data + buf->len - max_bytes, '\n', max_bytes);
	keep = nl ? buf->len - (size_t)(nl + 1 - buf->data) : max_bytes;
	drop = buf->len - keep;
	memmove(buf->data, buf->data + drop, keep);
	buf->len = keep;
	buf->data[keep] = '\0';
	return drop;
}

static void tty_mark_drop(size_t *mark, size_t drop)
{
	*mark = *mark > drop ? *mark - drop : 0;
}

/*
 * Save a row that scrolled off the screen. Drop the oldest row when the
 * history is full. Increase the offset while scrolled back to keep the same
 * rows visible. Allocation failure affects scrollback, not the text log.
 */
static void tty_history_push(struct fyai_terminal_view *view, int cols,
			     const struct fyvt_screen_cell *cells)
{
	struct tty_history_row *row;
	int slot;

	if (cols < 1 || view->hist_max < 1)
		return;
	if (!view->hist) {
		view->hist = calloc((size_t)view->hist_max, sizeof(*view->hist));
		if (!view->hist)
			return;
	}
	row = malloc(sizeof(*row) + (size_t)cols * sizeof(row->cells[0]));
	if (!row)
		return;
	row->cols = cols;
	memcpy(row->cells, cells, (size_t)cols * sizeof(row->cells[0]));
	if (view->hist_count == view->hist_max) {
		free(view->hist[view->hist_head]);
		view->hist[view->hist_head] = row;
		view->hist_head = (view->hist_head + 1) % view->hist_max;
	} else {
		slot = (view->hist_head + view->hist_count) % view->hist_max;
		view->hist[slot] = row;
		view->hist_count++;
	}
	if (view->scroll > 0) {
		if (view->scroll < view->hist_count)
			view->scroll++;
		fyai_terminal_view_damage_all(view);
	}
}

/* Retain a scrolled row, joining wrapped rows into their original line. */
static int tty_sb_pushline4(int cols, const struct fyvt_screen_cell *cells,
			    bool continuation, void *user)
{
	struct fyai_terminal_view *view = user;

	tty_history_push(view, cols, cells);
	if (!continuation && view->sb.len &&
	    fyai_buf_append_data(&view->sb, "\n", 1))
		return 0;
	if (tty_append_cells(&view->sb, cells, cols))
		return 0;
	(void)tty_compact(&view->sb, view->max_bytes);
	return 1;
}

static int tty_cb_damage(struct fyvt_rect rect, void *user)
{
	struct fyai_terminal_view *view = user;

	tty_damage(view, rect.start_row, rect.end_row - 1);
	return 1;
}

static int tty_cb_movecursor(struct fyvt_pos pos, struct fyvt_pos oldpos,
			     int visible, void *user)
{
	struct fyai_terminal_view *view = user;

	(void)oldpos;
	view->cursor_row = pos.row;
	view->cursor_col = pos.col;
	view->cursor_visible = !!visible;
	view->cursor_moved = true;
	return 1;
}

/* Record cursor visibility for the surface renderer. */
static int tty_cb_settermprop(enum fyvt_prop prop, union fyvt_value *val,
			      void *user)
{
	struct fyai_terminal_view *view = user;

	if (prop == FYVT_PROP_CURSORVISIBLE) {
		view->cursor_visible = val->boolean;
		view->cursor_moved = true;
	} else if (prop == FYVT_PROP_MOUSE) {
		view->mouse = val->number;
	}
	return 1;
}

/* Without a moverect callback, libfyvterm damages moved rows for us. */
/* The program set the clipboard (OSC 52): pass the text to the terminal of the
 * user when the last fragment arrives. */
static int tty_cb_selection_set(enum fyvt_selection_mask mask,
				struct fyvt_string_fragment frag, void *user)
{
	struct fyai_terminal_view *view = user;

	(void)mask;
	if (frag.initial)
		view->copy.len = 0;
	if (frag.len && fyai_buf_append_data(&view->copy, frag.str, frag.len))
		return 0;
	if (frag.final && view->copy.len)
		(void)fyai_ui_copy(fyai_terminal_view_ctx(view), view->copy.data,
				   view->copy.len);
	return 1;
}

static const struct fyvt_selection_callbacks tty_selection_callbacks = {
	.set = tty_cb_selection_set,
};

static const struct fyvt_screen_callbacks tty_screen_callbacks = {
	.damage = tty_cb_damage,
	.movecursor = tty_cb_movecursor,
	.settermprop = tty_cb_settermprop,
	.sb_pushline4 = tty_sb_pushline4,
};

/* True when screen row @row continues the line above it. */
static bool tty_row_continues(struct fyai_terminal_view *view, int row)
{
	const struct fyvt_line_info *info;

	info = fyvt_state_get_lineinfo(fyvt_obtain_state(view->vt), row);
	return info && info->continuation;
}

/* Send each completed line to the live display, while there are lines. */
static void tty_line_report(struct fyai_terminal_view *view)
{
	size_t end;

	if (!view->line_cb || view->mode != TTYSCR_LINE)
		return;
	/* Report up to the end of the last completed line. */
	end = view->log_line;
	if (end <= view->line_sent)
		return;
	view->line_cb(view->line_data, SHELL_OUTPUT_STDOUT,
		      view->log.data + view->line_sent, end - view->line_sent);
	view->line_sent = end;
}

/* Decide whether an escape sequence changes lines or addresses the screen. */
static bool tty_csi_draws(const char *seq, size_t len, char final)
{
	static const char draw[] = "ABCDEFGHfdJrsu";
	unsigned long param;
	char *end;

	if (final && strchr(draw, final))
		return true;
	if (final != 'h' && final != 'l')
		return false;
	if (!len || seq[0] != '?')
		return false;

	/* A private mode: the alternate screen and mouse reporting draw. */
	param = strtoul(seq + 1, &end, 10);
	switch (param) {
	case 47:
	case 1000:
	case 1002:
	case 1003:
	case 1006:
	case 1047:
	case 1048:
	case 1049:
		return true;
	default:
		break;
	}
	return false;
}

/* Track the active DEC alternate buffer independently of screen addressing. */
bool fyai_terminal_sniff(struct fyai_terminal_sniff *sn, const char *data,
			 size_t len)
{
	size_t i;
	unsigned char c;

	for (i = 0; i < len; i++) {
		c = (unsigned char)data[i];
		/* A carriage return that no newline follows overwrites the row. */
		if (sn->pending_cr) {
			sn->pending_cr = false;
			if (c != '\n')
				return true;
		}
		if (c == 0x1b || c == '\b')
			return true;
		if (c == '\r')
			sn->pending_cr = true;
	}
	return false;
}

static void tty_csi_alt_screen(struct fyai_terminal_view *view,
			       const char *seq, size_t len, char final)
{
	const char *p, *end;
	unsigned long param;

	if ((final != 'h' && final != 'l') || !len || seq[0] != '?')
		return;
	p = seq + 1;
	end = seq + len;
	while (p < end) {
		char *next;

		param = strtoul(p, &next, 10);
		if (next == p)
			break;
		if (param == 47 || param == 1047 || param == 1049) {
			view->mode = final == 'h' ? TTYSCR_ALT_ACTIVE :
						      TTYSCR_ALT_EXITED;
			if (final == 'h')
				view->alt_screen_used = true;
			/* Switching screens resets scrollback. */
			if (view->scroll) {
				view->scroll = 0;
				fyai_terminal_view_damage_all(view);
			}
		}
		p = next < end && *next == ';' ? next + 1 : end;
	}
}

static void tty_log_putc(struct fyai_terminal_view *view, char c)
{
	if (fyai_buf_append_data(&view->log, &c, 1))
		return;
}

/* Add one byte to the plain line log, applying overwrite controls. */
static void tty_log_feed(struct fyai_terminal_view *view, unsigned char c)
{
	size_t drop;

	switch (view->scan) {
	case TTYSC_TEXT:
		break;
	case TTYSC_ESC:
		if (c == '[') {
			view->scan = TTYSC_CSI;
			view->csi_len = 0;
		} else if (c == ']' || c == 'P' || c == 'X' || c == '^' ||
			   c == '_') {
			view->scan = TTYSC_STR;
		} else if (c == '(' || c == ')' || c == '*' || c == '+' ||
			   c == '#' || c == ' ') {
			view->scan = TTYSC_SKIP;
		} else {
			/* ESC M and ESC c move or reset the screen. */
			if ((c == 'M' || c == 'c' || c == 'D' || c == 'E') &&
			    view->mode == TTYSCR_LINE)
				view->mode = TTYSCR_SCREEN;
			view->scan = TTYSC_TEXT;
		}
		return;
	case TTYSC_CSI:
		if (c >= 0x40 && c <= 0x7e) {
			tty_csi_alt_screen(view, view->csi, view->csi_len,
					   (char)c);
			if (tty_csi_draws(view->csi, view->csi_len, (char)c) &&
			    view->mode == TTYSCR_LINE)
				view->mode = TTYSCR_SCREEN;
			view->scan = TTYSC_TEXT;
			return;
		}
		if (view->csi_len < sizeof(view->csi) - 1)
			view->csi[view->csi_len++] = (char)c;
		view->csi[view->csi_len] = '\0';
		return;
	case TTYSC_STR:
		if (c == 0x07)
			view->scan = TTYSC_TEXT;
		else if (c == 0x1b)
			view->scan = TTYSC_STR_ESC;
		return;
	case TTYSC_STR_ESC:
		view->scan = c == 0x1b ? TTYSC_STR_ESC : TTYSC_TEXT;
		return;
	case TTYSC_SKIP:
		view->scan = TTYSC_TEXT;
		return;
	}

	/*
	 * A terminal turns a newline into a carriage return and a newline,
	 * so a carriage return is only an overwrite when another character
	 * follows it. Its meaning is decided by the byte after it.
	 */
	if (view->pending_cr) {
		view->pending_cr = false;
		if (c != '\n') {
			view->log.len = view->log_line;
			if (view->log.data)
				view->log.data[view->log.len] = '\0';
			if (view->log_read > view->log.len)
				view->log_read = view->log.len;
			if (view->line_sent > view->log.len)
				view->line_sent = view->log.len;
		}
	}

	switch (c) {
	case 0x1b:
		view->scan = TTYSC_ESC;
		return;
	case '\r':
		view->pending_cr = true;
		return;
	case '\n':
		tty_log_putc(view, '\n');
		view->log_line = view->log.len;
		tty_line_report(view);
		drop = tty_compact(&view->log, view->max_bytes);
		if (drop) {
			tty_mark_drop(&view->log_line, drop);
			tty_mark_drop(&view->log_read, drop);
			tty_mark_drop(&view->line_sent, drop);
		}
		return;
	case '\b':
		if (view->log.len > view->log_line) {
			view->log.len--;
			if (view->log.data)
				view->log.data[view->log.len] = '\0';
		}
		return;
	case '\t':
		tty_log_putc(view, '\t');
		return;
	default:
		break;
	}
	if (c < 0x20 || c == 0x7f)
		return;
	tty_log_putc(view, (char)c);
}

/*
 * The emulator made a reply to a query from the program. The reply is input
 * for the program and not content for the screen. Send it to the owner of the
 * view, because only the owner can write to the terminal of the program.
 */
static void tty_cb_output(const char *s, size_t len, void *user)
{
	struct fyai_terminal_view *view = user;

	if (!view->reply_cb || !s || !len)
		return;
	view->reply_cb(s, len, view->reply_data);
}

/*
 * Give the emulator the colours of the terminal that this run draws on: the
 * default colours and the ANSI palette that the probe read. A program in the
 * view then reads and draws the same colours as one outside it, and an
 * indexed colour resolves to what the host terminal shows. A colour that the
 * probe did not get keeps the emulator default.
 */
static void tty_view_adopt_palette(struct fyai_terminal_view *view)
{
	const struct fypal_term *term;
	struct fyvt_state *state = fyvt_obtain_state(view->vt);
	struct fyai_ctx *ctx = fyai_terminal_view_ctx(view);
	union fyvt_color fg, bg, col;
	bool has_fg, has_bg;
	int i;

	if (!ctx || !ctx->cfg)
		return;
	term = fyai_terminal_probe(ctx->cfg);
	has_fg = term->flags & FYPAL_TERM_FOREGROUND;
	has_bg = term->flags & FYPAL_TERM_BACKGROUND;
	if (has_fg)
		fyvt_color_rgb(&fg, term->foreground >> 16,
			       term->foreground >> 8, term->foreground);
	if (has_bg)
		fyvt_color_rgb(&bg, term->background >> 16,
			       term->background >> 8, term->background);
	fyvt_screen_set_default_colors(view->screen, has_fg ? &fg : NULL,
				       has_bg ? &bg : NULL);
	for (i = 0; i < 16; i++) {
		if (!(term->ansi_known & (1U << i)))
			continue;
		fyvt_color_rgb(&col, term->ansi[i] >> 16, term->ansi[i] >> 8,
			       term->ansi[i]);
		fyvt_state_set_palette_color(state, i, &col);
	}
}

struct fyai_terminal_view *fyai_terminal_view_create(struct fyai_ctx *ctx,
						     int rows, int cols,
						     size_t max_bytes)
{
	struct fyai_terminal_view *view;
	struct fyvt_cfg vtcfg;

	view = calloc(1, sizeof(*view));
	fyai_error_check(ctx, view, err,
			 "terminal: could not allocate the view");

	view->ctx = ctx;
	view->rows = rows > 0 ? rows : FYAI_TTY_ROWS_DEFAULT;
	view->cols = cols > 0 ? cols : FYAI_TTY_COLS_DEFAULT;
	view->max_bytes = max_bytes;
	view->scan = TTYSC_TEXT;
	/* An empty range: first above last. Nothing is painted yet. */
	view->damage_first = 1;
	view->damage_last = 0;
	view->cursor_visible = true;

	fyvt_cfg_default(&vtcfg);
	vtcfg.rows = view->rows;
	vtcfg.cols = view->cols;
	view->vt = fyvt_create(&vtcfg);
	fyai_error_check(ctx, view->vt, err,
			 "terminal: could not create the emulator");
	/* fyvt_create() starts in 8-bit mode; without this every byte above 0x7f
	 * is taken as a separate character and text is mangled. */
	fyvt_set_utf8(view->vt, 1);
	/*
	 * Collect the replies that the emulator makes. Without a callback the
	 * emulator keeps each reply in an internal buffer. No component reads
	 * that buffer, and it increases with each query.
	 */
	fyvt_output_set_callback(view->vt, tty_cb_output, view);
	view->screen = fyvt_obtain_screen(view->vt);
	fyvt_screen_set_callbacks(view->screen, &tty_screen_callbacks, view);
	/* Enable the alternate buffer selected by DECSET 1049. */
	fyvt_screen_enable_altscreen(view->screen, 1);
	/* Without this the ABI-compatible sb_pushline is called instead, and a
	 * line that needed several rows cannot be joined again. */
	fyvt_screen_callbacks_has_pushline4(view->screen);
	/*
	 * Reflow a line that a resize makes fit differently. It is what the
	 * program sees, and it keeps a joined line joined across a resize.
	 */
	fyvt_screen_enable_reflow(view->screen, true);
	/*
	 * A renderer paints whole rows, so cell damage would only make the
	 * screen layer report the same rows in more pieces.
	 */
	fyvt_screen_set_damage_merge(view->screen, FYVT_DAMAGE_ROW);
	fyvt_state_set_selection_callbacks(fyvt_obtain_state(view->vt),
					   &tty_selection_callbacks, view,
					   view->copy_buf, sizeof(view->copy_buf));
	fyvt_screen_reset(view->screen, 1);
	tty_view_adopt_palette(view);
	/* The reset damages the screen; a first paint draws all of it. */
	fyai_terminal_view_damage_all(view);
	return view;

err:
	if (view)
		fyai_terminal_view_destroy(view);
	return NULL;
}

void fyai_terminal_view_destroy(struct fyai_terminal_view *view)
{
	int i;

	if (!view)
		return;
	if (view->vt)
		fyvt_destroy(view->vt);
	if (view->hist)
		for (i = 0; i < view->hist_count; i++)
			free(view->hist[(view->hist_head + i) %
					view->hist_max]);
	free(view->hist);
	free(view->sb.data);
	free(view->copy.data);
	free(view->log.data);
	free(view);
}

int fyai_terminal_view_feed(struct fyai_terminal_view *view, const char *data,
			    size_t len)
{
	size_t written;
	size_t i;

	if (!view || !data || !len)
		return 0;

	if (!view->binary && fyut_data_is_binary(data, len))
		view->binary = true;
	view->raw_bytes += len;
	/*
	 * The result for a stream that is not text is its size, and never its
	 * screen. Thus there is no reason to interpret it. Interpretation
	 * would also give the emulator the bytes of a file as terminal
	 * output, which they are not. The capture path applies the same rule
	 * before it renders a chunk.
	 */
	if (view->binary)
		return 0;

	/* The screen is interpreted from the same bytes as the line log. */
	written = fyvt_input_write(view->vt, data, len);
	fyai_error_check(fyai_terminal_view_ctx(view), written == len, err,
			 "terminal: could not interpret all input bytes");
	/*
	 * Damage of a row is merged until it is flushed. Without this the
	 * report of the row just written stays inside the screen layer, and a
	 * renderer draws everything except what appeared.
	 */
	fyvt_screen_flush_damage(view->screen);
	for (i = 0; i < len; i++)
		tty_log_feed(view, (unsigned char)data[i]);
	return 0;

err:
	return -1;
}

void fyai_terminal_view_resize(struct fyai_terminal_view *view, int rows,
			       int cols)
{
	if (!view || rows <= 0 || cols <= 0 ||
	    (rows == view->rows && cols == view->cols))
		return;
	view->rows = rows;
	view->cols = cols;
	/* Preserve screen-addressed rows until the application repaints them. */
	fyvt_screen_enable_reflow(view->screen, view->mode == TTYSCR_LINE);
	fyvt_set_size(view->vt, rows, cols);
	fyvt_screen_enable_reflow(view->screen, true);
	fyai_terminal_view_damage_all(view);
}

void fyai_terminal_view_line_cb(struct fyai_terminal_view *view,
				shell_output_fn cb, void *userdata)
{
	if (!view)
		return;
	view->line_cb = cb;
	view->line_data = userdata;
}

void fyai_terminal_view_reply_cb(struct fyai_terminal_view *view,
				 fyai_terminal_reply_fn cb, void *userdata)
{
	if (!view)
		return;
	view->reply_cb = cb;
	view->reply_data = userdata;
}

void fyai_terminal_view_paste(struct fyai_terminal_view *view, bool start,
			      fyai_terminal_reply_fn cb, void *userdata)
{
	fyai_terminal_reply_fn reply_cb;
	void *reply_data;

	if (!view || !view->vt || !cb)
		return;
	/* The emulator writes the marker to its output, which is the reply
	 * callback: point it at @cb for the call. */
	reply_cb = view->reply_cb;
	reply_data = view->reply_data;
	view->reply_cb = cb;
	view->reply_data = userdata;
	if (start)
		fyvt_keyboard_start_paste(view->vt);
	else
		fyvt_keyboard_end_paste(view->vt);
	view->reply_cb = reply_cb;
	view->reply_data = reply_data;
}

/*
 * Write a reply to the program at the other end of @fd. A reply is only a few
 * bytes, thus a terminal that is full becomes ready again quickly. Wait for a
 * short time instead of discarding the reply. If the terminal stays full, the
 * program does not read its input, and it does not wait for a reply.
 */
void fyai_terminal_reply_write(int fd, const char *data, size_t len)
{
	struct pollfd pfd;
	size_t sent = 0;
	ssize_t n;
	int rc;

	if (fd < 0 || !data || !len)
		return;
	while (sent < len) {
		n = write(fd, data + sent, len - sent);
		if (n > 0) {
			sent += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			pfd.fd = fd;
			pfd.events = POLLOUT;
			pfd.revents = 0;
			rc = poll(&pfd, 1, FYAI_TERMINAL_REPLY_WAIT_MS);
			if (rc > 0)
				continue;
		}
		return;
	}
}

bool fyai_terminal_view_screen_mode(const struct fyai_terminal_view *view)
{
	return view && view->mode != TTYSCR_LINE;
}

bool fyai_terminal_view_binary(const struct fyai_terminal_view *view)
{
	return view && view->binary;
}

size_t fyai_terminal_view_raw_bytes(const struct fyai_terminal_view *view)
{
	return view ? view->raw_bytes : 0;
}

void fyai_terminal_view_size(const struct fyai_terminal_view *view, int *rowsp,
			     int *colsp)
{
	if (!view)
		return;
	if (rowsp)
		*rowsp = view->rows;
	if (colsp)
		*colsp = view->cols;
}

/* Render rows [@first, @last) of the screen, joining continued rows. */
static char *tty_screen_text(struct fyai_terminal_view *view, int first,
			     int last, int col, int cols, bool with_sb,
			     size_t *lenp)
{
	struct fyai_buf out = {};
	struct fyvt_screen_cell *cells;
	struct fyvt_pos pos;
	int row, i, rc;

	cells = calloc((size_t)view->cols, sizeof(*cells));
	fyai_error_check(fyai_terminal_view_ctx(view), cells, fail,
			 "terminal: could not allocate screen cells");

	if (with_sb && view->sb.len) {
		rc = fyai_buf_append_data(&out, view->sb.data,
						  view->sb.len);
		fyai_error_check(fyai_terminal_view_ctx(view), !rc, fail,
				 "terminal: could not retain scrollback");
	}

	for (row = first; row < last; row++) {
		if (out.len && !tty_row_continues(view, row)) {
			rc = fyai_buf_append_data(&out, "\n", 1);
			fyai_error_check(fyai_terminal_view_ctx(view), !rc, fail,
					 "terminal: could not join screen rows");
		}
		for (i = 0; i < cols; i++) {
			pos.row = row;
			pos.col = col + i;
			if (!fyvt_screen_get_cell(view->screen, pos,
						   &cells[i]))
				memset(&cells[i], 0, sizeof(cells[i]));
		}
		rc = tty_append_cells(&out, cells, cols);
		fyai_error_check(fyai_terminal_view_ctx(view), !rc, fail,
				 "terminal: could not append screen cells");
	}
	free(cells);

	/* A screen is mostly blank at the bottom; do not send empty rows. */
	fyai_buf_trim(&out);
	/* A command that printed nothing leaves an empty screen. That is a
	 * result, not a failure, so it must not be a null buffer. */
	if (!out.data) {
		*lenp = 0;
		return strdup("");
	}
	*lenp = out.len;
	return out.data;

fail:
	free(cells);
	free(out.data);
	return NULL;
}

/* Return the part of the line log that was not read yet. */
static char *tty_log_text(struct fyai_terminal_view *view, size_t from,
			  bool advance, size_t *lenp)
{
	size_t len;
	char *out;

	len = view->log.len > from ? view->log.len - from : 0;
	out = malloc(len + 1);
	fyai_error_check(fyai_terminal_view_ctx(view), out, err,
			 "terminal: could not allocate line output");
	if (len)
		memcpy(out, view->log.data + from, len);
	out[len] = '\0';
	if (advance)
		view->log_read = view->log.len;
	*lenp = len;
	return out;

err:
	return NULL;
}

char *fyai_terminal_view_read(struct fyai_terminal_view *view,
			      enum fyai_terminal_read what,
			      const struct fyai_terminal_region *region,
			      size_t *lenp)
{
	int first, last, col, cols;

	if (!view)
		return NULL;
	*lenp = 0;

	switch (what) {
	case FYAITR_REGION:
		if (!region)
			return NULL;
		first = region->row > 0 ? region->row : 0;
		last = region->rows > 0 ? first + region->rows : view->rows;
		col = region->col > 0 ? region->col : 0;
		cols = region->cols > 0 ? region->cols : view->cols - col;
		if (last > view->rows)
			last = view->rows;
		if (col + cols > view->cols)
			cols = view->cols - col;
		if (first >= last || cols <= 0)
			return strdup("");
		return tty_screen_text(view, first, last, col, cols, false,
				       lenp);
	case FYAITR_SCREEN:
		return tty_screen_text(view, 0, view->rows, 0, view->cols,
				       false, lenp);
	case FYAITR_NEW:
		/*
		 * What is new for a program that draws is the picture it
		 * draws; the bytes that made it are cursor movements.
		 */
		if (view->mode == TTYSCR_ALT_ACTIVE ||
		    view->mode == TTYSCR_SCREEN)
			return tty_screen_text(view, 0, view->rows, 0,
					       view->cols, false, lenp);
		return tty_log_text(view, view->log_read, true, lenp);
	case FYAITR_ALL:
		if (view->mode == TTYSCR_ALT_ACTIVE)
			return tty_screen_text(view, 0, view->rows, 0,
					       view->cols, false, lenp);
		if (view->mode == TTYSCR_SCREEN) {
			char *text = tty_screen_text(view, 0, view->rows, 0,
						     view->cols, true, lenp);

			/* Use the log when exit restores an empty primary screen. */
			if (text && !*lenp && view->log.len) {
				free(text);
				return tty_log_text(view, 0, false, lenp);
			}
			return text;
		}
		return tty_log_text(view, 0, false, lenp);
	}
	return NULL;
}

/* The xterm 256-colour entry that is nearest to the colour: the 6x6x6 cube or
 * the grey ramp. The first 16 entries are the palette of the terminal, which
 * an RGB value does not name. */
unsigned char fyai_term_nearest_256(unsigned char r, unsigned char g, unsigned char b)
{
	static const unsigned char level[6] = { 0, 95, 135, 175, 215, 255 };
	int ci[3] = { 0, 0, 0 }, rgb[3] = { r, g, b };
	int i, k, d, best, cdist = 0, gdist, gi, grey;

	for (i = 0; i < 3; i++) {
		best = 1 << 30;
		for (k = 0; k < 6; k++) {
			d = abs(rgb[i] - level[k]);
			if (d < best) {
				best = d;
				ci[i] = k;
			}
		}
		cdist += (rgb[i] - level[ci[i]]) * (rgb[i] - level[ci[i]]);
	}
	/* The grey ramp is 8, 18, ... 238. */
	grey = (r + g + b) / 3;
	gi = (grey - 8 + 5) / 10;
	if (gi < 0)
		gi = 0;
	if (gi > 23)
		gi = 23;
	gdist = 0;
	for (i = 0; i < 3; i++)
		gdist += (rgb[i] - (8 + gi * 10)) * (rgb[i] - (8 + gi * 10));
	if (gdist < cdist)
		return (unsigned char)(232 + gi);
	return (unsigned char)(16 + 36 * ci[0] + 6 * ci[1] + ci[2]);
}

uint32_t fyai_term_color_value(const struct fyai_term_color *c)
{
	if (c->is_default)
		return FYTIM_COLOR_DEFAULT;
	if (c->indexed)
		return FYTIM_COLOR_INDEXED | c->index;
	return ((uint32_t)c->r << 16) | ((uint32_t)c->g << 8) | c->b;
}

static void tty_cell_color(const struct fyai_terminal_view *view,
			   const union fyvt_color *src, struct fyai_term_color *dst,
			   bool background)
{
	union fyvt_color col = *src;
	bool palette;

	dst->is_default = background ? FYVT_COLOR_IS_DEFAULT_BG(&col)
				     : FYVT_COLOR_IS_DEFAULT_FG(&col);
	dst->indexed = false;
	palette = FYVT_COLOR_IS_INDEXED(&col);
	dst->index = palette ? col.indexed.idx : 0;
	/* An indexed colour means nothing to another terminal: resolve it. */
	fyvt_screen_convert_color_to_rgb(view->screen, &col);
	dst->r = col.rgb.red;
	dst->g = col.rgb.green;
	dst->b = col.rgb.blue;
	/* A terminal that cannot show the RGB value gets an index: the entry of
	 * its own palette for an ANSI colour, the nearest else. */
	if (dst->is_default || fyai_ui_truecolor(fyai_terminal_view_ctx(view)))
		return;
	dst->indexed = true;
	if (!palette || dst->index >= 16)
		dst->index = fyai_term_nearest_256(dst->r, dst->g, dst->b);
}

bool fyai_terminal_view_cell(const struct fyai_terminal_view *view, int row,
			     int col, struct fyai_term_cell *cell)
{
	const struct tty_history_row *hr;
	struct fyvt_screen_cell vc;
	struct fyvt_pos pos;
	int i, srow;

	if (!view || !cell || row < 0 || col < 0 || row >= view->rows ||
	    col >= view->cols)
		return false;

	memset(cell, 0, sizeof(*cell));
	/* Negative screen rows select scrollback rows. */
	srow = row - view->scroll;
	if (srow < 0) {
		hr = view->hist[(view->hist_head + view->hist_count + srow) %
				view->hist_max];
		/* Cells beyond the saved row are blank. */
		if (col >= hr->cols)
			return true;
		vc = hr->cells[col];
	} else {
		pos.row = srow;
		pos.col = col;
		if (!fyvt_screen_get_cell(view->screen, pos, &vc))
			return false;
	}

	for (i = 0; i < FYAI_TERM_CELL_CHARS &&
		    i < FYVT_MAX_CHARS_PER_CELL; i++)
		cell->chars[i] = vc.chars[i];
	cell->width = vc.width;
	cell->bold = !!vc.attrs.bold;
	cell->underline = vc.attrs.underline != FYVT_UNDERLINE_OFF;
	cell->italic = !!vc.attrs.italic;
	cell->blink = !!vc.attrs.blink;
	cell->reverse = !!vc.attrs.reverse;
	cell->strike = !!vc.attrs.strike;
	tty_cell_color(view, &vc.fg, &cell->fg, false);
	tty_cell_color(view, &vc.bg, &cell->bg, true);
	return true;
}

bool fyai_terminal_view_scroll(struct fyai_terminal_view *view, int delta)
{
	int scroll;

	if (!view || !delta)
		return false;
	/* Alternate-screen programs do not have scrollback. */
	scroll = view->mode == TTYSCR_ALT_ACTIVE ? 0 : view->scroll + delta;
	if (scroll > view->hist_count)
		scroll = view->hist_count;
	if (scroll < 0)
		scroll = 0;
	if (scroll == view->scroll)
		return false;
	view->scroll = scroll;
	fyai_terminal_view_damage_all(view);
	return true;
}

int fyai_terminal_view_set_history(struct fyai_terminal_view *view, int rows)
{
	struct tty_history_row **hist = NULL;
	int keep, drop, i;

	if (!view || rows < 0)
		return -1;
	if (rows == view->hist_max)
		return 0;
	keep = view->hist_count < rows ? view->hist_count : rows;
	drop = view->hist_count - keep;
	if (rows > 0 && view->hist) {
		hist = calloc((size_t)rows, sizeof(*hist));
		fyai_error_check(fyai_terminal_view_ctx(view), hist, err,
				 "terminal: could not allocate a history of %d rows",
				 rows);
	}
	/* Keep the newest rows in chronological order. */
	for (i = 0; i < view->hist_count; i++) {
		if (i < drop)
			free(view->hist[(view->hist_head + i) % view->hist_max]);
		else if (hist)
			hist[i - drop] = view->hist[(view->hist_head + i) %
						   view->hist_max];
	}
	free(view->hist);
	view->hist = hist;
	view->hist_max = rows;
	view->hist_head = 0;
	view->hist_count = hist ? keep : 0;
	if (view->scroll > view->hist_count) {
		view->scroll = view->hist_count;
		fyai_terminal_view_damage_all(view);
	}
	return 0;

err:
	return -1;
}

bool fyai_terminal_view_mouse(const struct fyai_terminal_view *view)
{
	return view && view->mouse != FYVT_PROP_MOUSE_NONE;
}

bool fyai_terminal_view_mouse_motion(const struct fyai_terminal_view *view)
{
	return view && view->mouse > FYVT_PROP_MOUSE_CLICK;
}

bool fyai_terminal_view_scroll_live(struct fyai_terminal_view *view)
{
	return view && fyai_terminal_view_scroll(view, -view->scroll);
}

void fyai_terminal_view_scroll_extent(const struct fyai_terminal_view *view,
				      int *totalp, int *topp)
{
	int count = view ? view->hist_count : 0;
	int scroll = view ? view->scroll : 0;

	if (totalp)
		*totalp = count + (view ? view->rows : 0);
	if (topp)
		*topp = count - scroll;
}

void fyai_terminal_view_cursor(const struct fyai_terminal_view *view,
			       int *rowp, int *colp, bool *visiblep)
{
	if (!view)
		return;
	if (rowp)
		*rowp = view->cursor_row;
	if (colp)
		*colp = view->cursor_col;
	/* Hide the live-screen cursor while displaying scrollback. */
	if (visiblep)
		*visiblep = view->cursor_visible && !view->scroll;
}

bool fyai_terminal_view_take_damage(struct fyai_terminal_view *view,
				    int *firstp, int *lastp)
{
	if (!view || view->damage_first > view->damage_last) {
		if (view)
			view->cursor_moved = false;
		return false;
	}
	if (firstp)
		*firstp = view->damage_first;
	if (lastp)
		*lastp = view->damage_last;
	view->damage_first = 1;
	view->damage_last = 0;
	view->cursor_moved = false;
	return true;
}

bool fyai_terminal_view_dirty(const struct fyai_terminal_view *view)
{
	return view && (view->damage_first <= view->damage_last ||
			view->cursor_moved);
}

void fyai_terminal_view_damage_all(struct fyai_terminal_view *view)
{
	if (!view)
		return;
	view->damage_first = 0;
	view->damage_last = view->rows - 1;
	view->cursor_moved = true;
}

bool fyai_terminal_view_used_alt_screen(const struct fyai_terminal_view *view)
{
	return view && view->alt_screen_used;
}

/* Append the UTF-8 form of @cp to @out. */
static int tty_sgr_utf8(struct fyai_buf *out, uint32_t cp)
{
	char b[4];
	size_t n;

	if (cp < 0x80) {
		b[0] = (char)cp;
		n = 1;
	} else if (cp < 0x800) {
		b[0] = (char)(0xc0 | (cp >> 6));
		b[1] = (char)(0x80 | (cp & 0x3f));
		n = 2;
	} else if (cp < 0x10000) {
		b[0] = (char)(0xe0 | (cp >> 12));
		b[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		b[2] = (char)(0x80 | (cp & 0x3f));
		n = 3;
	} else {
		b[0] = (char)(0xf0 | (cp >> 18));
		b[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
		b[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
		b[3] = (char)(0x80 | (cp & 0x3f));
		n = 4;
	}
	return fyai_buf_append_data(out, b, n);
}

/* Whether two cells draw with the same style. */
static bool tty_sgr_same(const struct fyai_term_cell *a,
			 const struct fyai_term_cell *b)
{
	return a->bold == b->bold && a->underline == b->underline &&
	       a->italic == b->italic && a->blink == b->blink &&
	       a->reverse == b->reverse && a->strike == b->strike &&
	       a->fg.is_default == b->fg.is_default &&
	       (a->fg.is_default || (a->fg.r == b->fg.r &&
				     a->fg.g == b->fg.g &&
				     a->fg.b == b->fg.b)) &&
	       a->bg.is_default == b->bg.is_default &&
	       (a->bg.is_default || (a->bg.r == b->bg.r &&
				     a->bg.g == b->bg.g &&
				     a->bg.b == b->bg.b));
}

/* Append the escape that selects the style of @c from the default. */
static int tty_sgr_style(struct fyai_buf *out,
			 const struct fyai_term_cell *c)
{
	char buf[96];
	int n;

	n = snprintf(buf, sizeof(buf), "\x1b[0%s%s%s%s%s%s",
		     c->bold ? ";1" : "", c->italic ? ";3" : "",
		     c->underline ? ";4" : "", c->blink ? ";5" : "",
		     c->reverse ? ";7" : "", c->strike ? ";9" : "");
	if (n < 0 || fyai_buf_append_data(out, buf, (size_t)n))
		return -1;
	if (!c->fg.is_default) {
		n = snprintf(buf, sizeof(buf), ";38;2;%u;%u;%u",
			     c->fg.r, c->fg.g, c->fg.b);
		if (n < 0 || fyai_buf_append_data(out, buf, (size_t)n))
			return -1;
	}
	if (!c->bg.is_default) {
		n = snprintf(buf, sizeof(buf), ";48;2;%u;%u;%u",
			     c->bg.r, c->bg.g, c->bg.b);
		if (n < 0 || fyai_buf_append_data(out, buf, (size_t)n))
			return -1;
	}
	return fyai_buf_append_data(out, "m", 1);
}

/* Whether @c draws nothing: a blank with no style of its own. */
static bool tty_sgr_blank(const struct fyai_term_cell *c)
{
	return (!c->chars[0] || c->chars[0] == ' ') && !c->reverse &&
	       !c->underline && !c->strike && c->bg.is_default;
}

int fyai_terminal_view_rows_sgr(const struct fyai_terminal_view *view,
				const char *margin, bool cursor,
				struct fyai_buf *out)
{
	struct fyai_term_cell cell, prev, plain;
	int rows = 0, cols = 0, crow = -1, ccol = -1, row, col, last, i;
	bool visible = false, styled;

	if (!view || !out)
		return -1;
	fyai_terminal_view_size(view, &rows, &cols);
	if (cursor)
		fyai_terminal_view_cursor(view, &crow, &ccol, &visible);
	if (!visible)
		crow = -1;
	memset(&plain, 0, sizeof(plain));
	plain.fg.is_default = plain.bg.is_default = true;
	for (row = 0; row < rows; row++) {
		if (margin && fyai_buf_append_data(out, margin,
							  strlen(margin)))
			return -1;
		/* The blanks that end a row are not drawn. */
		for (last = cols - 1; last >= 0; last--) {
			if (row == crow && last == ccol)
				break;
			if (!fyai_terminal_view_cell(view, row, last, &cell) ||
			    !tty_sgr_blank(&cell))
				break;
		}
		prev = plain;
		styled = false;
		for (col = 0; col <= last; col++) {
			if (!fyai_terminal_view_cell(view, row, col, &cell))
				break;
			/* The program left its cursor here: draw it reversed. */
			if (row == crow && col == ccol)
				cell.reverse = !cell.reverse;
			if (!tty_sgr_same(&cell, &prev)) {
				if (tty_sgr_style(out, &cell))
					return -1;
				prev = cell;
				styled = true;
			}
			if (!cell.chars[0]) {
				if (fyai_buf_append_data(out, " ", 1))
					return -1;
				continue;
			}
			for (i = 0; i < FYAI_TERM_CELL_CHARS && cell.chars[i];
			     i++)
				if (tty_sgr_utf8(out, cell.chars[i]))
					return -1;
			/* A wide glyph covers the cell after it. */
			if (cell.width > 1)
				col += cell.width - 1;
		}
		if (styled && fyai_buf_append_data(out, "\x1b[0m", 4))
			return -1;
		if (fyai_buf_append_data(out, "\n", 1))
			return -1;
	}
	return 0;
}
