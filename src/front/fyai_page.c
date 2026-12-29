/* SPDX-License-Identifier: MIT */
/*
 * fyai_page.c - the live screen as one UI Markdown page.
 *
 * The page states what the band stack draws in C: the transcript view, the
 * work pane, the header, the prompt between two rules and the status. The
 * components that draw a slot are the terminal library's; this file writes
 * the source, renders it and hands the rows and the regions over.
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libfymd4c.h>
#include <libfytimui.h>

#include "fyai.h"
#include "fyai_config.h"
#include "fyai_markdown.h"
#include "fyai_page.h"
#include "fyai_panel.h"
#include "fyai_schema.h"
#include "fyai_terminal.h"
#include "fyai_chrome.h"
#include "fyai_workpane.h"

const struct fyai_page_action *
fyai_page_action_find(const struct fyai_page_action *actions, size_t n,
		      const char *name, size_t len)
{
	size_t i;

	for (i = 0; actions && name && i < n; i++)
		if (strlen(actions[i].name) == len &&
		    !strncmp(actions[i].name, name, len))
			return &actions[i];
	return NULL;
}
struct page_panel {
	struct page_panel *next;
	char *id;
	struct fyai_panel *view;
	/* Borrowed from the current frame builder until the next transcription. */
	fy_generic source, focus;
	enum fyai_panel_type type;
	bool active;
};

struct fyai_page {
	struct fyai_ctx *ctx;
	struct page_panel *panels;
	/* The actions the document may name, for a review, which has no
	 * state of a frame to take them from. */
	const struct fyai_page_action *actions;
	size_t nactions;
	struct fymd_renderer *renderer;	/* UI renderer at @cols */
	int cols;
	int margin_cols;
	struct fyai_buf source;
	/* The page drawn as cells: a surface in the "canvas" slot under every
	 * other slot, and the grid it is drawn from. */
	struct fytim_surface *canvas;
	struct fytim_cell *cells;
	struct fytim_links *links;	/* the canvas links, for this frame */
	int cells_rows, cells_cols;
	size_t cells_alloc;
	struct fyai_buf blank;	/* the blank rows the page is set with */
	/* The ids of the acts of the heads, which the page is set with. */
	char act_ids[FYTIM_PAGE_REGIONS_MAX][FYTIM_PAGE_ID_MAX + 1];
	/* The document the page transcribes: the embedded one, or the file of
	 * display/page, which lives in @doc_gb. @doc_path is the setting the
	 * page was made for, and @rejected says why its file was not used. */
	struct fy_generic_builder *doc_gb;
	fy_generic doc;
	char *doc_path;
	char *rejected;
	/* The last frame, for /page: its state lives in @frame_gb until the
	 * next frame, and its regions are copied. */
	struct fy_generic_builder *frame_gb;
	fy_generic last_state;
	size_t last_nregions;
	struct {
		char id[FYTIM_PAGE_ID_MAX + 1];
		bool act;
		int row, col, width, height;
	} last_regions[FYTIM_PAGE_REGIONS_MAX];
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_page_ctx(const struct fyai_page *o)
{
	return o->ctx;
}

static struct page_panel *page_panel_find(struct fyai_page *pg, const char *id)
{
	struct page_panel *p;

	for (p = pg->panels; p; p = p->next)
		if (!strcmp(p->id, id))
			return p;
	return NULL;
}

static int page_panel_bind(struct fyai_page *pg, const char *id,
			   enum fyai_panel_type type, fy_generic source,
			   fy_generic focus)
{
	struct page_panel *p = page_panel_find(pg, id);

	if (!p) {
		p = calloc(1, sizeof(*p));
		if (!p)
			return -1;
		p->id = strdup(id);
		p->source = p->focus = fy_invalid;
		p->type = type;
		p->view = fyai_panel_create(fyai_page_ctx(pg), type);
		if (!p->id || !p->view) {
			free(p->id);
			fyai_panel_destroy(p->view);
			free(p);
			return -1;
		}
		p->next = pg->panels;
		pg->panels = p;
	}
	if (p->active)
		return -1;
	if (p->type != type || !p->view) {
		fyai_panel_destroy(p->view);
		p->view = fyai_panel_create(fyai_page_ctx(pg), type);
		p->type = type;
		if (!p->view)
			return -1;
	}
	p->active = true;
	p->source = source;
	p->focus = focus;
	return 0;
}

const char *fyai_page_panel_focus(struct fyai_page *pg, const char *id)
{
	struct page_panel *p = pg && id ? page_panel_find(pg, id) : NULL;

	return p ? fy_castp(&p->focus, "") : NULL;
}

bool fyai_page_panel_scroll(struct fyai_page *pg, const char *action)
{
	struct page_panel *p;
	const char *slash;
	bool up, page;

	if (!pg || !action)
		return false;
	slash = strrchr(action, '/');
	if (!slash)
		return false;
	up = !strcmp(slash + 1, "up") || !strcmp(slash + 1, "page-up");
	page = !strncmp(slash + 1, "page-", 5);
	if (!up && strcmp(slash + 1, "down") && strcmp(slash + 1, "page-down"))
		return false;
	for (p = pg->panels; p; p = p->next)
		if (p->active && strlen(p->id) == (size_t)(slash - action) &&
		    !strncmp(p->id, action, (size_t)(slash - action))) {
			fyai_panel_scroll(p->view, up ? -1 : 1, page);
			return true;
		}
	return false;
}

static void page_panels_prune(struct fyai_page *pg, bool all)
{
	struct page_panel **pp = &pg->panels, *p;

	while ((p = *pp)) {
		if (!all && p->active) {
			pp = &p->next;
			continue;
		}
		*pp = p->next;
		free(p->id);
		fyai_panel_destroy(p->view);
		free(p);
	}
}

/*
 * Append @text to a row of Markdown: no tag of UI Markdown can open in it, a
 * newline cannot end the row, and SGR is removed, because the renderer would
 * strip it from the source anyway. At the start of a row, *@row_start is set
 * and leading blanks are removed: four of them make an indented code block.
 * *@row_start is cleared once the row holds text.
 */
static int page_append_text(struct fyai_buf *out, const char *text,
			    bool *row_start)
{
	char *copy, *p, *o;
	int rc;

	if (fy_str_empty(text))
		return 0;
	copy = markdown_ui_escape(text);
	if (!copy)
		return -1;
	for (p = o = copy; *p; p++) {
		if (*p == '\x1b' && p[1] == '[') {
			p += 2;
			while (*p && !(*p >= '@' && *p <= '~'))
				p++;
			if (!*p)
				break;
			continue;
		}
		if (*row_start && (*p == ' ' || *p == '\t' || *p == '\n' ||
				   *p == '\r'))
			continue;
		*row_start = false;
		*o++ = (*p == '\n' || *p == '\r') ? ' ' : *p;
	}
	*o = '\0';
	rc = fyai_buf_append(out, copy);
	free(copy);
	return rc;
}

/* Whether page_append_text() writes anything of @text: a byte that is not a
 * blank, outside an SGR sequence. */
static bool page_text_visible(const char *text)
{
	const char *p;

	for (p = text ? text : ""; *p; p++) {
		if (*p == '\x1b' && p[1] == '[') {
			p += 2;
			while (*p && !(*p >= '@' && *p <= '~'))
				p++;
			if (!*p)
				break;
			continue;
		}
		if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
			return true;
	}
	return false;
}

static int page_slot(struct fyai_buf *out, const char *id, int rows)
{
	char buf[256];

	if (rows < 1)
		return 0;
	snprintf(buf, sizeof(buf), "<fy-slot id=\"%s\" height=\"%d\"/>\n\n",
		 id, rows);
	return fyai_buf_append(out, buf);
}

/* The header row and the blank row above it, as the band stack draws them. */
#define FYAI_PAGE_HEADER_ROWS 2

/*
 * @text in @gb with its UI tags escaped. The header and the status are UI
 * Markdown that hold values fyai did not write, so no value can open a tag of
 * the page. Each is one row: a line break becomes a space, as the band stack
 * folds it. Leading blanks go, as Markdown removes them from the band stack.
 * A row that cannot be escaped is drawn empty.
 */
static fy_generic page_escaped(struct fy_generic_builder *gb, const char *text)
{
	fy_generic v;
	char *escaped, *p;

	while (text && (*text == ' ' || *text == '\t'))
		text++;
	if (fy_str_empty(text))
		return fy_value(gb, "");
	escaped = markdown_ui_escape(text);
	if (!escaped)
		return fy_value(gb, "");
	for (p = escaped; *p; p++)
		if (*p == '\n' || *p == '\r')
			*p = ' ';
	v = fy_value(gb, escaped);
	free(escaped);
	return v;
}

/* One row of broken text: @n bytes at @p. */
struct page_seg {
	const char *p;
	size_t n;
};

/*
 * Break @text into rows of at most @width columns, at spaces, and inside a
 * word longer than a row. Fill up to @max of @seg, or none when @seg is NULL,
 * and return the rows the text takes, one at least. The segments borrow @text.
 */
static size_t page_wrap(const char *text, int width, struct page_seg *seg,
			size_t max)
{
	const char *p = text ? text : "", *ws, *we, *cs = NULL, *ce = NULL;
	size_t n = 0, step;
	int w, col = 0, cw;

	if (width < 1)
		width = 1;
#define PAGE_WRAP_EMIT(s_, e_) do { \
		if (seg && n < max) { \
			seg[n].p = (s_); \
			seg[n].n = (size_t)((e_) - (s_)); \
		} \
		n++; \
	} while (0)
	while (*p) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		ws = p;
		while (*p && *p != ' ')
			p++;
		we = p;
		w = fymd_str_width(ws, (size_t)(we - ws));
		if (w < 0)
			w = (int)(we - ws);
		if (cs && col + 1 + w <= width) {
			ce = we;
			col += 1 + w;
			continue;
		}
		if (cs)
			PAGE_WRAP_EMIT(cs, ce);
		cs = NULL;
		while (w > width) {
			/* A word wider than a row is cut by characters. */
			for (ce = ws, cw = 0; *ce && cw < width; ce += step, cw++)
				for (step = 1; (ce[step] & 0xc0) == 0x80; )
					step++;
			PAGE_WRAP_EMIT(ws, ce);
			ws = ce;
			w = fymd_str_width(ws, (size_t)(we - ws));
			if (w < 0)
				w = (int)(we - ws);
		}
		cs = ws;
		ce = we;
		col = w;
	}
	if (cs)
		PAGE_WRAP_EMIT(cs, ce);
	else if (!n)
		PAGE_WRAP_EMIT(p, p);
#undef PAGE_WRAP_EMIT
	return n;
}

/* The text of a row of the page with line breaks folded to blanks. */
static char *page_fold(const char *text)
{
	char *c = strdup(text ? text : ""), *q;

	for (q = c; q && *q; q++)
		if (*q == '\n' || *q == '\r' || *q == '\t')
			*q = ' ';
	return c;
}

/* Columns that the label of an option leaves after "N. [x] " at @cols. */
static int page_ask_label_width(const struct fyai_page_ask *ask, size_t i,
				int cols)
{
	char num[40];

	snprintf(num, sizeof(num), "%zu. %s", i + 1, ask->multi ? "[ ] " : "");
	return cols - 1 - 4 - (int)strlen(num);
}

static const char *page_str(const char *s);

/*
 * The rows of the heading of a question: its header and text, broken to the
 * columns, and the progress at the end of the last row, or on a row of its
 * own when it does not fit. Append them to *@outp when @gb is given, and
 * return how many they are. The header takes the first row, and the rows
 * after it start under the text.
 */
static int page_ask_heading(struct fy_generic_builder *gb, fy_generic *outp,
			    const struct fyai_page_ask *ask, int cols)
{
	char tail[48] = "", *work;
	struct page_seg *seg;
	int hdr, pad, width, last, rows, k;
	size_t n, nseg;
	char *text;

	hdr = fymd_str_width(ask->header ? ask->header : "",
			     strlen(ask->header ? ask->header : ""));
	if (hdr < 0)
		hdr = 0;
	pad = 2 + hdr + 2;
	width = cols - 1 - pad;
	if (ask->count > 1)
		snprintf(tail + strlen(tail), sizeof(tail) - strlen(tail),
			 "  (%zu of %zu)", ask->index + 1, ask->count);
	if (ask->waiting > 0)
		snprintf(tail + strlen(tail), sizeof(tail) - strlen(tail),
			 "  (%d more)", ask->waiting);
	work = page_fold(ask->question);
	if (!work)
		return 1;
	nseg = page_wrap(work, width, NULL, 0);
	seg = calloc(nseg, sizeof(*seg));
	if (!seg) {
		free(work);
		return 1;
	}
	n = page_wrap(work, width, seg, nseg);
	last = fymd_str_width(seg[n - 1].p, seg[n - 1].n);
	rows = (int)n + (*tail && last + (int)strlen(tail) > width);
	for (k = 0; gb && k < rows; k++) {
		bool text_row = (size_t)k < n, final = k == rows - 1;

		text = text_row ? strndup(seg[k].p, seg[k].n) : NULL;
		*outp = fy_append(gb, *outp, fy_mapping(gb,
			"text", page_str(text ? text : ""),
			"first", (_Bool)(k == 0),
			"cont", (_Bool)(k > 0),
			"pad", (long long)pad,
			"tail_progress", (_Bool)(final && ask->count > 1 &&
						 !ask->review),
			"tail_waiting", (_Bool)(final && ask->waiting > 0)));
		free(text);
	}
	free(seg);
	free(work);
	return rows;
}

/* The rows a question takes: its line, who asks, each option with its
 * description, and the hint. An option is broken into the rows that the page
 * draws for it, which page_ask_generic() gives. The review takes a line for
 * each answer. */
static int page_ask_rows(const struct fyai_page_ask *ask, int cols)
{
	const struct fyai_page_ask_option *o;
	char *c;
	int rows;
	size_t i;

	if (cols <= 0)
		cols = 80;
	if (ask->review)
		return 2 + (int)ask->nlines;
	rows = page_ask_heading(NULL, NULL, ask, cols) + 1 + !fy_str_empty(ask->from);
	for (i = 0; i < ask->noptions; i++) {
		o = &ask->options[i];
		c = page_fold(o->label);
		rows += c ? (int)page_wrap(c, page_ask_label_width(ask, i, cols),
					   NULL, 0) : 1;
		free(c);
		if (fy_str_empty(o->description))
			continue;
		c = page_fold(o->description);
		rows += c ? (int)page_wrap(c, cols - 1 - 7, NULL, 0) : 1;
		free(c);
	}
	return rows + (ask->npreview ? ask->npreview + 1 : 0);
}

int fyai_page_chrome_rows(const struct fyai_page_state *st)
{
	int rows = 0;

	if (!st)
		return 0;
	if (st->prompt_rows > 0)
		/* the header under its blank row, the prompt with its two framing
		 * rows, two status rows */
		rows = FYAI_PAGE_HEADER_ROWS + st->prompt_rows + 2 + 2;
	else
		rows = (!fy_str_empty(st->header) || !fy_str_empty(st->elapsed)) *
		       FYAI_PAGE_HEADER_ROWS +
		       (st->completion || !fy_str_empty(st->hint)) +
		       !fy_str_empty(st->status);
	if (st->pane_rows > 0 && !fy_str_empty(st->cap))
		rows++;
	if (st->pane_rows > 0)
		rows++;
	if (st->ask)
		rows += page_ask_rows(st->ask, st->screen_cols);
	/* The waiting lines stand on top of the input area, under a blank row. */
	if (st->pending_rows > 0)
		rows += st->pending_rows + 1;
	/* The todo panel stands above the prompt with the work pane. */
	rows += st->note_nlines;
	if (st->log_title && st->log_rows > 0)
		rows += st->log_rows + 1;
	/* The live panel, the fleet members then the work, stands under one
	 * blank row and has no heading. */
	return rows + (st->todo_shown ? st->todo_rows + 2 : 0) +
	       (st->fleet_shown || st->work.shown) +
	       (st->fleet_shown ? st->fleet_rows : 0) +
	       (st->work.shown ? st->work.rows : 0);
}

/* Show the panel *@shown of @rows when they fit with the rows of @frame
 * that come with it. */
static void page_fit_panel(struct fyai_page_state *st, int height, int rows,
			   int frame, bool *shown)
{
	int left;

	if (!*shown)
		return;
	*shown = false;
	left = height - fyai_page_chrome_rows(st) - st->pane_rows;
	*shown = rows + frame <= left;
}

int fyai_page_pending_budget(const struct fyai_page_state *st, int height)
{
	struct fyai_page_state base;
	int left, third;

	if (!st || height <= 0)
		return 0;
	base = *st;
	base.pending_rows = 0;
	left = height - fyai_page_chrome_rows(&base);
	third = height / 3;
	if (left > third)
		left = third;
	return left > 0 ? left : 0;
}

void fyai_page_fit(struct fyai_page_state *st, int height)
{
	bool todo, fleet, work;
	int left, budget;

	if (!st || height <= 0)
		return;
	/* A maximized tile takes every row but the hint under it. */
	if (st->pane_full && !st->popup_title) {
		st->pane_rows = height > 1 ? height - 1 : height;
		st->todo_rows = 0;
		st->todo_shown = false;
		st->fleet_rows = 0;
		st->fleet_shown = false;
		st->work.shown = false;
		st->transcript_rows = 0;
		return;
	}
	/* A popup covers the page: its heading, then its rows. */
	if (st->popup_title) {
		st->popup_rows = height > 1 ? height - 1 : 0;
		st->pane_rows = 0;
		st->todo_rows = 0;
		st->todo_shown = false;
		st->fleet_rows = 0;
		st->fleet_shown = false;
		st->work.shown = false;
		st->transcript_rows = 0;
		return;
	}
	/* The compact log takes at most a third of the page, and never the
	 * input. */
	if (st->log_title && st->log_rows > 0) {
		left = height / 3 - 1;
		if (st->log_rows > left)
			st->log_rows = left > 0 ? left : 0;
	}
	/* The waiting lines never take the input: the owner of the source drops
	 * the oldest lines to the rows granted here. */
	if (st->pending_rows > 0) {
		budget = fyai_page_pending_budget(st, height);
		if (st->pending_rows + 1 > budget)
			st->pending_rows = budget > 1 ? budget - 1 : 0;
	}
	/*
	 * The panels never take the input: each one stands when it fits with
	 * those before it, in the order todo, fleet, work. The fleet and the
	 * work share the blank row of the live panel.
	 */
	todo = st->todo_shown;
	fleet = st->fleet_shown;
	work = st->work.shown;
	st->todo_shown = st->fleet_shown = st->work.shown = false;
	st->todo_shown = todo;
	page_fit_panel(st, height, st->todo_rows, 2, &st->todo_shown);
	st->fleet_shown = fleet;
	page_fit_panel(st, height, st->fleet_rows, 1, &st->fleet_shown);
	st->work.shown = work;
	page_fit_panel(st, height, st->work.rows, !st->fleet_shown,
		       &st->work.shown);
	left = height - fyai_page_chrome_rows(st);
	/* The work outranks the transcript, which shows its last rows. */
	if (st->pane_rows > left) {
		st->pane_rows = left > 0 ? left : 0;
		st->transcript_rows = 0;
		return;
	}
	left -= st->pane_rows;
	/* The live rows share the transcript region. */
	st->transcript_rows = left;
}

/* @n blanks that Markdown keeps at the start of a row: a margin. */
static int page_space(struct fyai_buf *out, int n)
{
	char tag[32];

	if (n < 1)
		return 0;
	if (n == 1)
		return fyai_buf_append(out, "<fy-space/>");
	snprintf(tag, sizeof(tag), "<fy-space n=\"%d\"/>", n);
	return fyai_buf_append(out, tag);
}

static int page_style(struct fyai_buf *out, const char *sgr)
{
	return fy_str_empty(sgr) ? 0 : fyai_buf_append(out, sgr);
}

/*
 * The gutter of the status row: the activity mark without its colour, padded
 * to @cols, or a blank gutter. The mark keeps the status text in its column.
 */
static int page_gutter(struct fyai_buf *out, const char *activity,
		       int cols)
{
	struct fyai_buf mark = {0};
	bool row_start = true;
	int width = 0, rc;

	if (cols < 1)
		return 0;
	rc = page_append_text(&mark, activity, &row_start);
	if (!rc && mark.data)
		width = (int)fymd_str_width(mark.data, mark.len);
	if (!rc && width > 0 && width <= cols)
		rc = fyai_buf_append(out, mark.data) ||
		     page_space(out, cols - width);
	else if (!rc)
		rc = page_space(out, cols);
	free(mark.data);
	return rc;
}

/*
 * The rows of the tracks of @g for @cells, as the terminal library solves a
 * pane: a tile that spans rows asks each of them for its share.
 */
static void page_grid_rows(const struct fyai_workpane_grid *g,
			   const struct fyai_page_cell *cells, int n,
			   int height, int *h)
{
	int natural[FYAI_WORKPANE_GRID_MAX];
	int i, r, rs, nat, fixed = 0, flex = 0, want = 0, left, sum, big, give;

	for (r = 0; r < g->rows; r++)
		natural[r] = 0;
	for (i = 0; i < n; i++) {
		rs = cells[i].row_span > 0 ? cells[i].row_span : 1;
		if (cells[i].row < 0 || cells[i].row >= g->rows)
			continue;
		nat = (cells[i].rows + rs - 1) / rs;
		for (r = cells[i].row; r < cells[i].row + rs && r < g->rows; r++)
			if (nat > natural[r])
				natural[r] = nat;
	}
	for (r = 0; r < g->rows; r++) {
		if (g->row_size[r] == FYAI_WORKPANE_TRACK_FIT) {
			h[r] = natural[r] > 0 ? natural[r] : 1;
			fixed += h[r];
		} else if (g->row_size[r] > 0) {
			h[r] = g->row_size[r];
			fixed += h[r];
		} else {
			h[r] = natural[r] > 0 ? natural[r] : 1;
			want += h[r];
			flex++;
		}
	}
	if (height <= 0)
		return;
	/* Sized rows that overrun the height are cut back, newest first. */
	for (r = g->rows - 1; r >= 0 && fixed + flex > height; r--)
		while (h[r] > 1 && fixed + flex > height &&
		       g->row_size[r] != 0) {
			h[r]--;
			fixed--;
		}
	if (flex < 1)
		return;
	left = height - fixed;
	if (left < flex)
		left = flex;
	if (want == left)
		return;
	for (r = 0; r < g->rows; r++) {
		if (g->row_size[r] != 0)
			continue;
		h[r] = want > 0 ? (int)(((long)h[r] * left) / want) : 1;
		if (h[r] < 1)
			h[r] = 1;
	}
	/* Rounding leaves a remainder; settle it on the tallest row. */
	for (;;) {
		sum = 0;
		big = -1;
		for (r = 0; r < g->rows; r++)
			if (g->row_size[r] == 0) {
				sum += h[r];
				if (big < 0 || h[r] > h[big])
					big = r;
			}
		if (big < 0 || sum == left)
			break;
		if (sum < left) {
			h[big]++;
			continue;
		}
		give = -1;
		for (r = 0; r < g->rows; r++)
			if (g->row_size[r] == 0 && h[r] > 1 &&
			    (give < 0 || h[r] > h[give]))
				give = r;
		if (give < 0)
			break;
		h[give]--;
	}
}

/* Whether @cell stands inside @g. */
static bool page_cell_placed(const struct fyai_workpane_grid *g,
			     const struct fyai_page_cell *cell)
{
	int rs = cell->row_span > 0 ? cell->row_span : 1;
	int cs = cell->col_span > 0 ? cell->col_span : 1;

	return cell->row >= 0 && cell->col >= 0 && cell->row + rs <= g->rows &&
	       cell->col + cs <= g->cols;
}

/* The tallest head of the tiles of @cells that start on the row @row. */
static int page_row_head(const struct fyai_workpane_grid *g,
			 const struct fyai_page_cell *cells, int n, int row)
{
	int i, head = 0;

	for (i = 0; i < n; i++)
		if (cells[i].row == row && page_cell_placed(g, &cells[i]) &&
		    cells[i].head_rows > head)
			head = cells[i].head_rows;
	return head;
}

/*
 * The side column of @lay in @g: the lead in column 0, then each of the @n
 * tiles in a panel of the tile rows of @lay in column 1, and a row that
 * takes what the panels leave. A zoomed tile takes the whole column.
 */
void fyai_page_side_place(const struct fyai_page_layout *lay, int n,
			  bool zoomed, struct fyai_workpane_grid *g)
{
	int i;

	memset(g, 0, sizeof(*g));
	if (n > FYAI_WORKPANE_GRID_MAX - 1)
		n = FYAI_WORKPANE_GRID_MAX - 1;
	g->cols = 2;
	g->col_size[1] = lay->pane_cols;
	for (i = 0; i < n; i++) {
		g->row_size[i] = zoomed || lay->tile_rows < 1 ? 0 :
				 lay->tile_rows;
		g->place[i].row = i;
		g->place[i].col = 1;
		g->place[i].row_span = g->place[i].col_span = 1;
	}
	g->rows = n;
	if (!zoomed && lay->tile_rows > 0)
		g->row_size[g->rows++] = 0;
}

int fyai_page_grid(struct fyai_ctx *ctx, const struct fyai_workpane_grid *g,
		   const struct fyai_page_cell *cells, int n, int height,
		   const char *sep, int sep_cols, struct fyai_buf *out,
		   int *rowsp)
{
	return fyai_page_grid_lead(ctx, g, cells, n, height, sep, sep_cols,
				   NULL, out, rowsp);
}

int fyai_page_grid_lead(struct fyai_ctx *ctx,
			const struct fyai_workpane_grid *g,
			const struct fyai_page_cell *cells, int n, int height,
			const char *sep, int sep_cols, const char *lead,
			struct fyai_buf *out, int *rowsp)
{
	int h[FYAI_WORKPANE_GRID_MAX];
	char buf[256];
	int i, r, c, rows = 0, span, rs, cs, head, rc;

	fyai_error_check(ctx, g && g->rows > 0 && g->cols > 0 &&
			 g->rows <= FYAI_WORKPANE_GRID_MAX &&
			 g->cols <= FYAI_WORKPANE_GRID_MAX &&
			 (n <= 0 || cells), err_out,
			 "cannot build an invalid page grid");
	page_grid_rows(g, cells, n, height, h);
	for (r = 0; r < g->rows; r++)
		rows += h[r];
	if (rowsp)
		*rowsp = rows;
	if (!out)
		return 0;

	rc = fyai_buf_append(out, "<fy-grid rows=\"");
	fyai_error_check(ctx, !rc, err_out, "cannot write the page grid rows");
	for (r = 0; r < g->rows; r++) {
		rc = snprintf(buf, sizeof(buf), "%s%d", r ? "," : "", h[r]);
		fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
				 "cannot format page grid row %d", r);
		rc = fyai_buf_append(out, buf);
		fyai_error_check(ctx, !rc, err_out, "cannot write page grid row %d", r);
	}
	rc = fyai_buf_append(out, "\" cols=\"");
	fyai_error_check(ctx, !rc, err_out, "cannot write the page grid columns");
	for (c = 0; c < g->cols; c++) {
		if (g->col_size[c] > 0)
			rc = snprintf(buf, sizeof(buf), "%s%d", c ? "," : "",
				 g->col_size[c]);
		else
			rc = snprintf(buf, sizeof(buf), "%s*", c ? "," : "");
		fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
				 "cannot format page grid column %d", c);
		rc = fyai_buf_append(out, buf);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot write page grid column %d", c);
	}
	/* A separator that could end the attribute is not drawn. */
	if (fy_str_empty(sep) || sep_cols < 1 || strchr(sep, '"'))
		sep_cols = 0;
	rc = snprintf(buf, sizeof(buf), "\" gap=\"%d\"", sep_cols);
	fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
			 "cannot format the page grid gap");
	rc = fyai_buf_append(out, buf);
	fyai_error_check(ctx, !rc, err_out, "cannot write the page grid gap");
	if (sep_cols > 0) {
		rc = fyai_buf_append(out, " sep=\"");
		fyai_error_check(ctx, !rc, err_out,
				 "cannot start the page grid separator");
		rc = fyai_buf_append(out, sep);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot write the page grid separator");
		rc = fyai_buf_append(out, "\"");
		fyai_error_check(ctx, !rc, err_out,
				 "cannot end the page grid separator");
	}
	rc = fyai_buf_append(out, ">\n");
	fyai_error_check(ctx, !rc, err_out, "cannot open the page grid");
	if (lead) {
		rc = snprintf(buf, sizeof(buf),
			 "<fy-cell row=\"0\" col=\"0\" rowspan=\"%d\" "
			 "colspan=\"1\">\n\n<fy-slot id=\"%s\" height=\"%d\"/>"
			 "\n\n</fy-cell>\n", g->rows, lead, rows);
		fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
				 "cannot format the lead cell of the page grid");
		rc = fyai_buf_append(out, buf);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot write the lead cell of the page grid");
	}

	for (i = 0; i < n; i++) {
		if (!page_cell_placed(g, &cells[i]))
			continue;
		rs = cells[i].row_span > 0 ? cells[i].row_span : 1;
		cs = cells[i].col_span > 0 ? cells[i].col_span : 1;
		for (r = cells[i].row, span = 0; r < cells[i].row + rs; r++)
			span += h[r];
		/* The screens of one row stand level under the tallest head. A
		 * tile of text keeps its own chrome and takes no head. */
		head = cells[i].band ? 0 :
		       page_row_head(g, cells, n, cells[i].row);
		if (head > span - 1)
			head = span - 1;
		rc = snprintf(buf, sizeof(buf),
			 "<fy-cell row=\"%d\" col=\"%d\" rowspan=\"%d\" "
			 "colspan=\"%d\">\n\n",
			 cells[i].row, cells[i].col, rs, cs);
		fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
				 "cannot format page grid cell %d", i);
		rc = fyai_buf_append(out, buf);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot write page grid cell %d", i);
		if (head > 0 && cells[i].present != FYAI_WORKPANE_PRESENT_OUTPUT) {
			rc = snprintf(buf, sizeof(buf),
				 "<fy-slot id=\"head:%u\" height=\"%d\"/>\n\n",
				 cells[i].slot, head);
			fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf),
					 err_out, "cannot format tile %u head slot",
					 cells[i].slot);
			rc = fyai_buf_append(out, buf);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot write tile %u head slot", cells[i].slot);
		}
		rc = snprintf(buf, sizeof(buf),
			 "<fy-slot id=\"%s:%u\" height=\"%d\"/>\n\n"
			 "</fy-cell>\n", cells[i].band ? "text" :
			 cells[i].screen ? "screen" : "tile",
			 cells[i].slot, span - head);
		fyai_error_check(ctx, rc >= 0 && (size_t)rc < sizeof(buf), err_out,
				 "cannot format tile %u content slot", cells[i].slot);
		rc = fyai_buf_append(out, buf);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot write tile %u content slot", cells[i].slot);
	}
	rc = fyai_buf_append(out, "</fy-grid>\n\n");
	fyai_error_check(ctx, !rc, err_out, "cannot close the page grid");
	return 0;

err_out:
	return -1;
}

/* The embedded page document, data/page.yaml. */
#include "embedded_page.inc"

/*
 * The page document, parsed once. The builder lives as long as the process
 * and the document is read only, as the embedded catalogue is.
 */
static fy_generic page_doc(void)
{
	static struct fy_generic_builder *gb;
	static fy_generic doc = fy_invalid;
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	fy_generic_sized_string embedded;

	if (fy_is_valid(doc))
		return doc;
	if (!gb)
		gb = fy_generic_builder_create(&cfg);
	if (!gb)
		return fy_invalid;
	embedded.data = (const char *)FYAI_EMBEDDED_PAGE;
	embedded.size = FYAI_EMBEDDED_PAGE_LEN;
	doc = fy_parse(gb, embedded,
		       FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
	return doc;
}

static const char *page_str(const char *s)
{
	return s ? s : "";
}

static const char *page_ask_hint(const struct fyai_page_ask *ask)
{
	if (ask->review)
		return "Enter sends the answers \u00b7 \u2190 revises \u00b7 Esc cancels";
	if (ask->multi && ask->count > 1)
		return "Space toggles \u00b7 Enter confirms \u00b7 \u2190 back \u00b7 or type an answer";
	if (ask->multi)
		return "Space toggles \u00b7 Enter confirms \u00b7 or type an answer";
	if (ask->count > 1)
		return "\u2190 back \u00b7 or type an answer";
	return "or type an answer";
}

/* The question of the input area, as the document names it. */
/*
 * One row of an option for the page: @text, whose first row of the label is
 * the act of the option. A label and a description are broken to the columns
 * they have, so that a row of the option under the cursor keeps its bar and
 * its ground on every row.
 */
static fy_generic page_ask_row(struct fy_generic_builder *gb, fy_generic rows,
			       size_t opt, bool selected, const char *kind,
			       const char *seg, size_t len, int pad)
{
	char num[24], *t;
	fy_generic row;

	snprintf(num, sizeof(num), "%zu", opt + 1);
	t = strndup(seg, len);
	row = fy_mapping(gb,
		"text", page_str(t ? t : ""),
		"opt", num,
		"pad", (long long)pad,
		"sel_first", (_Bool)(selected && !strcmp(kind, "first")),
		"sel_cont", (_Bool)(selected && !strcmp(kind, "cont")),
		"sel_desc", (_Bool)(selected && !strcmp(kind, "desc")),
		"other_first", (_Bool)(!selected && !strcmp(kind, "first")),
		"other_cont", (_Bool)(!selected && !strcmp(kind, "cont")),
		"other_desc", (_Bool)(!selected && !strcmp(kind, "desc")));
	free(t);
	return fy_append(gb, rows, row);
}

/* Append the rows of option @i to @rows: its label, then its description. */
static fy_generic page_ask_option_rows(struct fy_generic_builder *gb,
				       fy_generic rows,
				       const struct fyai_page_ask *ask,
				       size_t i, bool selected,
				       const char *box, int cols)
{
	const struct fyai_page_ask_option *o = &ask->options[i];
	struct page_seg *seg;
	char *work, lead[32];
	size_t n, k, nseg;

	snprintf(lead, sizeof(lead), "%zu. %s", i + 1, box);
	work = page_fold(o->label);
	if (!work)
		return rows;
	nseg = page_wrap(work, page_ask_label_width(ask, i, cols), NULL, 0);
	seg = calloc(nseg, sizeof(*seg));
	if (seg) {
		n = page_wrap(work, page_ask_label_width(ask, i, cols), seg,
			      nseg);
		for (k = 0; k < n; k++) {
			char *line = NULL;

			if (!k && asprintf(&line, "%s%.*s", lead,
					   (int)seg[k].n, seg[k].p) < 0)
				line = NULL;
			rows = k ? page_ask_row(gb, rows, i, selected, "cont",
						seg[k].p, seg[k].n,
						(int)strlen(lead)) :
				   page_ask_row(gb, rows, i, selected, "first",
						line ? line : "",
						line ? strlen(line) : 0, 0);
			free(line);
		}
	}
	free(seg);
	free(work);
	if (fy_str_empty(o->description))
		return rows;
	work = page_fold(o->description);
	if (!work)
		return rows;
	nseg = page_wrap(work, cols - 1 - 7, NULL, 0);
	seg = calloc(nseg, sizeof(*seg));
	if (seg) {
		n = page_wrap(work, cols - 1 - 7, seg, nseg);
		for (k = 0; k < n; k++)
			rows = page_ask_row(gb, rows, i, selected, "desc",
					    seg[k].p, seg[k].n, 0);
	}
	free(seg);
	free(work);
	return rows;
}

static fy_generic page_ask_generic(struct fy_generic_builder *gb,
				   const char *focus, int cols,
				   const struct fyai_page_ask *ask)
{
	fy_generic rows = fy_seq_empty, lines = fy_seq_empty;
	fy_generic heading = fy_seq_empty;
	char box[8], progress[32];
	size_t i, sel;

	if (cols <= 0)
		cols = 80;

	if (!ask)
		return fy_mapping(gb, "question", "", "header", "", "from", "",
			"from_agent", false, "rows", rows, "heading", heading,
			"lines", lines, "hint", "", "progress", "",
			"progress_shown", false, "review", false,
			"preview_shown", false, "preview_rows", 0,
			"preview_title", "", "preview_option", false,
			"proposal_shown", false, "diff_shown", false,
			"diff", "", "proposal", "", "no_diff", true, "bar", "",
			"question_shown", false, "waiting", 0,
			"waiting_shown", false);
	/* The choices show a selection only while they hold the focus. */
	sel = fy_str_empty(focus) || !strcmp(focus, "choices") ?
	      ask->selected : (size_t)-1;
	for (i = 0; i < ask->noptions; i++) {
		snprintf(box, sizeof(box), "%s", !ask->multi ? "" :
			 ask->options[i].checked ? "[x] " : "[ ] ");
		rows = page_ask_option_rows(gb, rows, ask, i, i == sel, box,
					    cols);
	}
	if (!ask->review)
		(void)page_ask_heading(gb, &heading, ask, cols);
	for (i = 0; i < ask->nlines; i++)
		lines = fy_append(gb, lines, fy_mapping(gb,
			"header", page_str(ask->lines[i].header),
			"answer", page_str(ask->lines[i].answer)));
	snprintf(progress, sizeof(progress), "%zu of %zu", ask->index + 1,
		 ask->count);
	return fy_mapping(gb,
		"question", page_str(ask->question),
		"header", page_str(ask->header),
		"from", page_str(ask->from),
		"from_agent", (_Bool)!fy_str_empty(ask->from),
		"rows", rows,
		"heading", heading,
		"lines", lines,
		"hint", page_ask_hint(ask),
		"progress", progress,
		"progress_shown", (_Bool)(ask->count > 1 && !ask->review),
		"review", ask->review,
		"preview_shown", (_Bool)(ask->npreview > 0),
		"preview_rows", ask->npreview,
		"preview_title", page_str(ask->preview_title),
		"preview_option", (_Bool)(ask->npreview > 0 && !ask->proposal),
		"proposal_shown", (_Bool)!fy_str_empty(ask->proposal_text),
		"diff_shown", (_Bool)!fy_str_empty(ask->diff_text),
		"no_diff", (_Bool)fy_str_empty(ask->diff_text),
		"diff", page_str(ask->diff_text),
		"proposal", page_str(ask->proposal_text),
		"bar", ask->bar ? ask->bar : "\xe2\x96\x8c",
		"question_shown", (_Bool)!ask->review,
		"waiting", ask->waiting,
		"waiting_shown", (_Bool)(ask->waiting > 0));
}

/* The state of the live panel: the fleet members and the work, above or
 * below the prompt with the pane. */
static fy_generic page_live_generic(struct fy_generic_builder *gb,
				    const struct fyai_page_state *st)
{
	bool shown = st->fleet_shown || st->work.shown;

	return fy_mapping(gb,
		"shown", (bool)(shown && !st->pane_below),
		"below", (bool)(shown && st->pane_below),
		"fleet", (bool)st->fleet_shown,
		"work", (bool)st->work.shown);
}

/*
 * The state of @st that the document names. Every flag is decided here: the
 * document has no expressions.
 */
fy_generic fyai_page_state_generic(struct fy_generic_builder *gb,
				   const struct fyai_page_state *st)
{
	bool prompt = st->prompt_rows > 0, pane = st->pane_rows > 0;
	bool grid = !fy_str_empty(st->pane_source);
	bool hint = page_text_visible(st->hint);
	bool side = st->pane_side && grid;
	fy_generic ask = page_ask_generic(gb, st->input_focus, st->screen_cols, st->ask);
	fy_generic live = page_live_generic(gb, st);
	fy_generic work = fy_mapping(gb,
		"source", page_str(st->work.source),
		"rows", st->work.rows);

	return fy_mapping(gb,
		"input", fy_mapping(gb, "mode",
				    st->input_mode ? st->input_mode : "prompt",
			"focus", page_str(st->input_focus),
			"focused", fy_mapping(gb,
				st->input_focus ? st->input_focus : "", true)),
		"ask", ask,
		"screen", fy_mapping(gb,
			"cols", st->screen_cols > 0 ? st->screen_cols : 80,
			"rows", st->screen_rows > 0 ? st->screen_rows : 24),
		"transcript", fy_mapping(gb,
			"shown", (bool)!side,
			"rows", st->transcript_rows),
		"popup", fy_mapping(gb,
			"mode", st->popup_title ? "open" : "closed",
			"title", page_str(st->popup_title),
			"rows", st->popup_rows),
		"todo", fy_mapping(gb,
			"shown", (bool)st->todo_shown,
			"below", (bool)(st->todo_shown && st->pane_below),
			"source", page_str(st->todo_source),
			"rows", st->todo_rows),
		"fleet", fy_mapping(gb,
			"shown", (bool)st->fleet_shown,
			"below", (bool)(st->fleet_shown && st->pane_below),
			"source", page_str(st->fleet_source),
			"rows", st->fleet_rows),
		"live", live,
		"work", work,
		"note", fy_mapping(gb,
			"shown", (bool)(st->note_nlines > 0),
			"rows", st->note_nlines),
		"pending", fy_mapping(gb,
			"shown", (_Bool)(st->pending_rows > 0),
			"source", page_str(st->pending_source),
			"rows", st->pending_rows),
		"glyphs", fy_mapping(gb,
			"expand", st->glyph_expand ? st->glyph_expand :
				  "\xe2\x96\xa1",
			"collapse", st->glyph_collapse ? st->glyph_collapse :
				    "\xe2\x96\x81",
			"close", st->glyph_close ? st->glyph_close :
				 "\xc3\x97"),
		"log", fy_mapping(gb,
			"shown", (_Bool)(st->log_title && st->log_rows > 0),
			"title", page_str(st->log_title),
			"rows", st->log_rows),
		"layout", fy_mapping(gb,
			"name", st->layout ? st->layout : "band"),
		"pane", fy_mapping(gb,
			"above", (bool)(pane && !st->pane_below),
			"below", (bool)(pane && st->pane_below),
			"side", side,
			"full", (_Bool)(st->pane_full && grid),
			"normal", (_Bool)!(st->pane_full && grid),
			"cap", (bool)!fy_str_empty(st->cap),
			"cap_source", page_str(st->cap),
			"grid", grid,
			"grid_source", page_str(st->pane_source),
			"slot", (bool)!grid,
			"rows", st->pane_rows),
		"header", fy_mapping(gb,
			"shown", (bool)(prompt || !fy_str_empty(st->header) ||
					!fy_str_empty(st->elapsed)),
			"text", page_escaped(gb, st->header),
			"elapsed", page_str(st->elapsed),
			"on", page_str(st->header_on),
			"off", page_str(st->header_off)),
		"prompt", fy_mapping(gb,
			"card", (bool)(prompt && st->prompt_card),
			"rules", (bool)(prompt && !st->prompt_card),
			"rows", st->prompt_rows,
			"card_rows", st->prompt_rows + 2),
		"status", fy_mapping(gb,
			"shown", (bool)(prompt || st->completion || hint ||
					!fy_str_empty(st->status)),
			"completion", (bool)st->completion,
			"hint", (bool)(!st->completion && hint),
			"hint_blank", (bool)(!st->completion && !hint && prompt),
			"hint_text", page_str(st->hint),
			"row", (bool)(!fy_str_empty(st->status) || prompt),
			"text", page_escaped(gb, st->status),
			"activity", page_str(st->activity),
			"gutter", st->gutter_cols,
			"on", page_str(st->status_on),
			"off", page_str(st->status_off)));
}

/* The value at @path ("a.b") of @state, or fy_invalid. */
static fy_generic page_lookup(fy_generic state, const char *path)
{
	fy_generic v = state;
	const char *dot;
	char key[64];
	size_t len;

	while (fy_is_valid(v) && path && *path) {
		dot = strchr(path, '.');
		len = dot ? (size_t)(dot - path) : strlen(path);
		if (len >= sizeof(key))
			return fy_invalid;
		memcpy(key, path, len);
		key[len] = '\0';
		v = fy_get(v, key, fy_invalid);
		path = dot ? dot + 1 : path + len;
	}
	return v;
}

/* A walk of the page document: the state it names and where it writes. */
struct page_doc_ctx {
	struct fyai_ctx *ctx;
	struct fyai_page *page;
	fy_generic pages;
	fy_generic state;
	struct fyai_buf *out;
	int depth;
	/* The actions a document may name, and where the keys of its active
	 * cases go. */
	const struct fyai_page_action *actions;
	size_t nactions;
	struct fyai_page_keys *keys;
	/* Inside each: the item, which a name is looked up in first, and its
	 * position. */
	fy_generic item;
	bool in_each;
	long long index;
	/* The first reason the document does not transcribe goes to @why. A
	 * check walks every branch, whatever the state. */
	char *why;
	size_t why_size;
	bool check;
	/* A review marks each row with the area that holds it: the flag that
	 * shows the node, else the page it comes from. */
	bool review;
	const char *area;
	const char *each;	/* the list of the each the node is in, or NULL */
	/* The width of the cell being written, 0 for the page, and the rows
	 * of the left cell of the columns whose right cell is being written. */
	int cell_cols;
	int left_rows;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *page_doc_ctx_ctx(const struct page_doc_ctx *o)
{
	return o->ctx;
}

/* Pages of pages deeper than this do not transcribe. */
#define PAGE_DOC_DEPTH_MAX 8

static void page_why(char *why, size_t size, const char *fmt, va_list ap)
	__attribute__((format(printf, 3, 0)));

/* Write the reason @fmt to @why when it holds none yet. */
static void page_why(char *why, size_t size, const char *fmt, va_list ap)
{
	if (why && size && !why[0])
		vsnprintf(why, size, fmt, ap);
}

static int page_doc_fail(struct page_doc_ctx *c, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

/* Record why the document does not transcribe; the first reason stays. */
static int page_doc_fail(struct page_doc_ctx *c, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	page_why(c->why, c->why_size, fmt, ap);
	va_end(ap);
	return -1;
}

/* The value at @path: in the item of an each first, then in the state. */
static fy_generic page_doc_lookup(const struct page_doc_ctx *c,
				  const char *path)
{
	fy_generic v;

	if (c->in_each) {
		v = page_lookup(c->item, path);
		if (fy_is_valid(v))
			return v;
	}
	return page_lookup(c->state, path);
}

/* The position {index} or {number} of an each, into *@vp. */
static bool page_doc_position(const struct page_doc_ctx *c, const char *path,
			      long long *vp)
{
	if (!c->in_each)
		return false;
	if (!strcmp(path, "index"))
		*vp = c->index;
	else if (!strcmp(path, "number"))
		*vp = c->index + 1;
	else
		return false;
	return true;
}

/* Whether @node is shown: it names no flag, or its flag is set. */
static bool page_doc_shown(const struct page_doc_ctx *c, fy_generic node)
{
	fy_generic flag = fy_get(node, "if", fy_invalid);
	fy_generic v;

	/* A check walks the node whatever its flag. */
	if (c->check || !fy_is_valid(flag))
		return true;
	v = page_doc_lookup(c, fy_castp(&flag, ""));
	return fy_cast(v, false);
}

/* A number of the document: a literal, or a binding "{a.b}" of the state. */
static long long page_doc_int(const struct page_doc_ctx *c, fy_generic v)
{
	const char *s, *close;
	char path[64];
	fy_generic bound;
	long long n;
	size_t len;

	if (!fy_is_string(v))
		return fy_cast(v, 0LL);
	s = fy_castp(&v, "");
	close = strchr(s, '}');
	if (*s != '{' || !close || close[1])
		return 0;
	len = (size_t)(close - s - 1);
	if (len >= sizeof(path))
		return 0;
	memcpy(path, s + 1, len);
	path[len] = '\0';
	if (page_doc_position(c, path, &n))
		return n;
	bound = page_doc_lookup(c, path);
	return fy_cast(bound, 0LL);
}

/* Expand the bindings "{a.b}" of @tmpl with the state into @buf. */
static int page_doc_expand(const struct page_doc_ctx *c, const char *tmpl,
			   struct fyai_buf *buf)
{
	const char *p, *close;
	char path[64], one[2];
	long long pos;
	fy_generic v;
	size_t len;
	int rc;

	for (p = tmpl; *p; p++) {
		close = *p == '{' ? strchr(p, '}') : NULL;
		len = close ? (size_t)(close - p - 1) : 0;
		if (!close || len >= sizeof(path)) {
			one[0] = *p;
			one[1] = '\0';
			rc = fyai_buf_append(buf, one);
			fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
					 "cannot expand page document text");
			continue;
		}
		memcpy(path, p + 1, len);
		path[len] = '\0';
		if (page_doc_position(c, path, &pos)) {
			rc = snprintf(path, sizeof(path), "%lld", pos);
			fyai_error_check(page_doc_ctx_ctx(c), rc >= 0 && (size_t)rc < sizeof(path),
					 err_out, "cannot format a page item position");
			rc = fyai_buf_append(buf, path);
			fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
					 "cannot expand a page item position");
			p = close;
			continue;
		}
		v = page_doc_lookup(c, path);
		if (fy_is_string(v)) {
			rc = fyai_buf_append(buf, fy_castp(&v, ""));
			fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
					 "cannot expand a page document value");
		}
		if (fy_is_int(v)) {
			rc = snprintf(path, sizeof(path), "%lld", fy_cast(v, 0LL));
			fyai_error_check(page_doc_ctx_ctx(c), rc >= 0 && (size_t)rc < sizeof(path),
					 err_out, "cannot format a page document value");
			rc = fyai_buf_append(buf, path);
			fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
					 "cannot expand a page document value");
		}
		p = close;
	}
	return 0;

err_out:
	return -1;
}

/* The kind of @node: the first of @kinds that it holds, or -1. */
static int page_doc_kind(fy_generic node, const char *const *kinds, int n)
{
	int i;

	for (i = 0; i < n; i++)
		if (fy_is_valid(fy_get(node, kinds[i], fy_invalid)))
			return i;
	return -1;
}

enum page_doc_item { PDI_TEXT, PDI_SPACE, PDI_SGR, PDI_GUTTER, PDI_ROLE,
		     PDI_FILL, PDI_MARKUP, PDI_ACT };

/* Whether @s holds only the bytes of an act id. */
static bool page_id_chars(const char *s)
{
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr("_-.:/", *s))
			return false;
	return true;
}

/* An act: a label for an action of the document, with its argument. */
static int page_doc_act(struct page_doc_ctx *c, fy_generic act,
			bool *row_start)
{
	struct fyai_buf arg = {0}, text = {0};
	const char *action = fy_get(act, "action", "");
	const char *role;
	fy_generic v;
	char tag[FYTIM_PAGE_ID_MAX + 96];
	int rc = -1;

	if (!fyai_page_action_find(c->actions, c->nactions, action,
				   strlen(action)) || !page_id_chars(action)) {
		page_doc_fail(c, "an act names the unknown action '%s'", action);
		goto out;
	}
	v = fy_get(act, "arg", fy_invalid);
	if (fy_is_valid(v) && page_doc_expand(c, fy_castp(&v, ""), &arg))
		goto out;
	if (arg.data && (!page_id_chars(arg.data) || !*arg.data)) {
		page_doc_fail(c, "the argument of an act of '%s' is not an id",
			      action);
		goto out;
	}
	if (strlen(action) + (arg.data ? arg.len + 1 : 0) > FYTIM_PAGE_ID_MAX) {
		page_doc_fail(c, "the id of an act of '%s' is too long", action);
		goto out;
	}
	role = fy_get(act, "role", "");
	if (*role && !page_id_chars(role)) {
		page_doc_fail(c, "the role of an act of '%s' is not a name",
			      action);
		goto out;
	}
	/* role="NAME" styles the label with a role of the theme, in place of
	 * the underline of the action style. */
	rc = snprintf(tag, sizeof(tag), "<fy-act id=\"%s%s%s\"%s%s%s>", action,
		      arg.data ? ":" : "", arg.data ? arg.data : "",
		      *role ? " role=\"" : "", role, *role ? "\"" : "");
	fyai_error_check(page_doc_ctx_ctx(c), rc >= 0 && (size_t)rc < sizeof(tag), err_out,
			 "cannot format the page action '%s'", action);
	v = fy_get(act, "text", fy_invalid);
	rc = page_doc_expand(c, fy_castp(&v, ""), &text);
	fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
			 "cannot expand the text of page action '%s'", action);
	rc = fyai_buf_append(c->out, tag);
	fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
			 "cannot open page action '%s'", action);
	if (text.data) {
		rc = page_append_text(c->out, text.data, row_start);
		fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
				 "cannot write page action '%s'", action);
	}
	rc = fyai_buf_append(c->out, "</fy-act>");
	fyai_error_check(page_doc_ctx_ctx(c), !rc, err_out,
			 "cannot close page action '%s'", action);
	goto out;

err_out:
	rc = -1;
out:
	free(arg.data);
	free(text.data);
	return rc;
}

static int page_doc_items(struct page_doc_ctx *c, fy_generic items,
			  bool *row_start)
{
	static const char *const kinds[] = {
		"text", "space", "sgr", "gutter", "role", "fill",
		"markup", "act",
	};
	struct fyai_buf text = {0};
	fy_generic item, v, sub, bound;
	const char *s;
	char tag[160];
	int rc = 0;

	if (!fy_is_sequence(items))
		return page_doc_fail(c, "a row is not a list of items");
	fy_foreach(item, items) {
		if (rc)
			break;
		if (!page_doc_shown(c, item))
			continue;
		switch (page_doc_kind(item, kinds, 8)) {
		case PDI_TEXT:
			v = fy_get(item, "text", fy_invalid);
			text.len = 0;
			rc = page_doc_expand(c, fy_castp(&v, ""), &text);
			if (!rc && text.data)
				rc = page_append_text(c->out, text.data,
						      row_start);
			break;
		case PDI_SPACE:
			rc = page_space(c->out,
					(int)page_doc_int(c, fy_get(item, "space",
							       fy_invalid)));
			break;
		case PDI_SGR:
			v = fy_get(item, "sgr", fy_invalid);
			bound = page_doc_lookup(c, fy_castp(&v, ""));
			rc = page_style(c->out, fy_castp(&bound, ""));
			break;
		case PDI_GUTTER:
			sub = fy_get(item, "gutter", fy_invalid);
			v = fy_get(sub, "mark", fy_invalid);
			bound = page_doc_lookup(c, fy_castp(&v, ""));
			rc = page_gutter(c->out, fy_castp(&bound, ""),
					 (int)page_doc_int(c, fy_get(sub, "cols",
								fy_invalid)));
			break;
		case PDI_ROLE:
			sub = fy_get(item, "role", fy_invalid);
			snprintf(tag, sizeof(tag), "<fy-role name=\"%s\">",
				 fy_get(sub, "name", ""));
			rc = fyai_buf_append(c->out, tag) ||
			     page_doc_items(c, fy_get(sub, "items", fy_invalid),
					    row_start) ||
			     fyai_buf_append(c->out, "</fy-role>");
			break;
		case PDI_FILL:
			sub = fy_get(item, "fill", fy_invalid);
			s = fy_get(sub, "char", "");
			if (*s)
				snprintf(tag, sizeof(tag), "<fy-fill char=\"%s\"/>",
					 s);
			else
				snprintf(tag, sizeof(tag), "<fy-fill/>");
			rc = fyai_buf_append(c->out, tag);
			break;
		case PDI_MARKUP:
			v = fy_get(item, "markup", fy_invalid);
			bound = page_doc_lookup(c, fy_castp(&v, ""));
			s = fy_castp(&bound, "");
			rc = *s ? fyai_buf_append(c->out, s) : 0;
			/* Text after the markup is not at the start of the row. */
			if (*s)
				*row_start = false;
			break;
		case PDI_ACT:
			rc = page_doc_act(c, fy_get(item, "act", fy_invalid),
					  row_start);
			break;
		default:
			rc = page_doc_fail(c, "an item of a row is none of text, "
					   "space, sgr, gutter, role, fill, "
					   "markup or act");
			break;
		}
	}
	free(text.data);
	return rc;
}

enum page_doc_node { PDN_TIGHT, PDN_SLOT, PDN_SWITCH, PDN_EACH, PDN_DROP,
		     PDN_PAGE, PDN_MARKUP, PDN_ROW, PDN_BLANK,
		     PDN_COLUMNS, PDN_PANEL, PDN_KEYS };

static int page_doc_nodes(struct page_doc_ctx *c, fy_generic nodes);

static int page_doc_extent(struct page_doc_ctx *c, fy_generic size,
			   const char *dimension)
{
	int n, min, max;
	fy_generic screen;

	if (!fy_is_mapping(size))
		return (int)page_doc_int(c, size);
	screen = page_doc_lookup(c, "screen");
	n = (int)(fy_get(screen, dimension, 24LL) *
		  fy_number(fy_get(size, "fraction", fy_invalid), 1.0));
	min = fy_get(size, "min", 1);
	max = fy_get(size, "max", n);
	if (n > max)
		n = max;
	return n < min ? min : n;
}

static const char *page_doc_no_margin(void *userdata, size_t row)
{
	(void)userdata;
	(void)row;
	return "";
}

#define FYAI_TIGHT "<fy-tight>\n\n"

/* The rows of @len bytes of page source at @cols columns; -1 on failure. */
static int page_doc_measure(struct page_doc_ctx *c, const char *source,
			    size_t len, int cols)
{
	struct fyai_cfg *cfg = page_doc_ctx_ctx(c) ? page_doc_ctx_ctx(c)->cfg : NULL;
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r;
	size_t rows = 0;
	char *tight;
	int rc;

	if (cols < 1)
		return -1;
	if (cfg) {
		markdown_renderer_cfg(cfg, &rcfg,
				      markdown_color_enabled(cfg->color),
				      cfg->theme_variant, FYMD_RF_UI);
		rcfg.width = cols + markdown_gutter_cols(cfg);
		rcfg.sgr_input = FYMD_SGR_SAFE;
		r = markdown_renderer_new(cfg, &rcfg);
	} else {
		memset(&rcfg, 0, sizeof(rcfg));
		rcfg.flags = FYMD_RF_DEFAULT | FYMD_RF_UI | FYMD_RF_NO_COLOR;
		rcfg.sgr_input = FYMD_SGR_SAFE;
		rcfg.width = cols + markdown_gutter_cols(NULL);
		r = fymd_renderer_create(&rcfg);
	}
	if (!r)
		return -1;
	/* The page is one fy-tight, so its cells have no blank rows between
	 * blocks. */
	rc = fymd_renderer_set_height(r, 0);
	tight = malloc(len + sizeof(FYAI_TIGHT));
	if (!tight) {
		fymd_renderer_destroy(r);
		return -1;
	}
	memcpy(tight, FYAI_TIGHT, sizeof(FYAI_TIGHT) - 1);
	memcpy(tight + sizeof(FYAI_TIGHT) - 1, source, len);
	if (!rc)
		rc = fymd_measure_rows_with_margins(r, tight,
			len + sizeof(FYAI_TIGHT) - 1, page_doc_no_margin,
			NULL, &rows);
	free(tight);
	fymd_renderer_destroy(r);
	return rc ? -1 : (int)rows;
}

/*
 * The rows of a panel. A number or a fraction is the page's; `content` is the
 * rows its text renders to in its cell; `beside` is the rows of the left cell
 * less those above the panel. A walk that cannot measure gives the minimum.
 */
static int page_doc_panel_rows(struct page_doc_ctx *c, fy_generic rows,
			       enum fyai_panel_type type, const char *text)
{
	struct fyai_panel *panel;
	int n, min, max, total, top, shown, cols, above;

	if (!fy_is_mapping(rows) || fy_is_valid(fy_get(rows, "fraction",
						       fy_invalid)))
		return page_doc_extent(c, rows, "rows");
	min = fy_get(rows, "min", 1);
	n = min;
	if (fy_get(rows, "content", false) && page_doc_ctx_ctx(c) && !c->check) {
		cols = c->cell_cols > 1 ? c->cell_cols :
			(int)fy_get(page_doc_lookup(c, "screen"), "cols", 80LL);
		panel = fyai_panel_create(page_doc_ctx_ctx(c), type);
		if (panel && !fyai_panel_update(panel, text, cols - 1, 1)) {
			fyai_panel_extent(panel, &total, &top, &shown);
			n = total;
		}
		fyai_panel_destroy(panel);
		max = fy_get(rows, "max", n);
		if (n > max)
			n = max;
	} else if (c->left_rows > 0) {
		above = fy_get(rows, "beside", 0);
		n = c->left_rows - above;
	}
	return n < min ? min : n;
}

/* The keys that fyai keeps for itself: a document cannot bind them. */
static bool page_key_reserved(const char *name)
{
	return !strcmp(name, "Ctrl-]") || !strcasecmp(name, "Ctrl-t") ||
	       !strcmp(name, "Ctrl-Tab");
}

/* The keys of a transcribed case: each names a key and an action. */
static int page_doc_keys(struct page_doc_ctx *c, fy_generic keys)
{
	fy_generic key, action;
	const char *name, *act, *colon;

	if (!fy_is_valid(keys))
		return 0;
	if (!fy_is_mapping(keys))
		return page_doc_fail(c, "the keys of a case are not a mapping");
	if (fy_len(keys) > (size_t)FYAI_PAGE_KEYS_MAX)
		return page_doc_fail(c, "a case binds more than %d keys",
				     (int)FYAI_PAGE_KEYS_MAX);
	fy_foreach_key_value(key, action, keys) {
		name = fy_castp(&key, "");
		act = fy_castp(&action, "");
		/* A key can give its action an argument: "action:arg". */
		colon = strchr(act, ':');
		if (!*name)
			return page_doc_fail(c, "a key has no name");
		if (page_key_reserved(name))
			return page_doc_fail(c, "the key %s is kept by fyai",
					     name);
		if (!fyai_page_action_find(c->actions, c->nactions, act,
					   colon ? (size_t)(colon - act) :
						   strlen(act)))
			return page_doc_fail(c, "the key %s names the unknown "
					     "action '%s'", name, act);
		if (colon && (!colon[1] || !page_id_chars(colon + 1)))
			return page_doc_fail(c, "the argument of the key %s is "
					     "not an id", name);
		if (!c->keys)
			continue;
		if (c->keys->count >= FYAI_PAGE_KEYS_MAX)
			return page_doc_fail(c, "the cases shown bind more than "
					     "%d keys", (int)FYAI_PAGE_KEYS_MAX);
		c->keys->key[c->keys->count].name = name;
		c->keys->key[c->keys->count].action = act;
		c->keys->count++;
	}
	return 0;
}

/* A case of a switch: its keys, then its body, which it may leave out. */
static int page_doc_case(struct page_doc_ctx *c, fy_generic kase,
			 const char *name)
{
	fy_generic body = fy_get(kase, "body", fy_invalid);

	if (!fy_is_mapping(kase))
		return page_doc_fail(c, "the case '%s' is not a mapping", name);
	if (page_doc_keys(c, fy_get(kase, "keys", fy_invalid)))
		return -1;
	return fy_is_valid(body) ? page_doc_nodes(c, body) : 0;
}

/* The narrowest transcript a side column leaves. */
#define FYAI_PAGE_SIDE_MIN_COLS 20

/* The prefix of the id of a mark that names an area in a review. */
#define PAGE_REVIEW_MARK "review:"

/* In a review, the mark of the area at the start of a row: it takes no
 * column, so the row stands where it stands without it. */
static int page_review_mark(struct page_doc_ctx *c, bool blank)
{
	char tag[FYTIM_PAGE_ID_MAX + 32];

	if (!c->review || fy_str_empty(c->area))
		return 0;
	/* An item of an each is named in its list, and a blank row as one. */
	snprintf(tag, sizeof(tag),
		 "<fy-mark id=\"" PAGE_REVIEW_MARK "%s%s%s%s\"/>",
		 c->each ? c->each : "", c->each ? "/" : "", c->area,
		 blank ? "/blank" : "");
	return fyai_buf_append(c->out, tag);
}

static int page_doc_node_body(struct page_doc_ctx *c, fy_generic node)
{
	static const char *const kinds[] = {
		"tight", "slot", "switch", "each", "drop", "page", "markup", "row",
		"blank", "columns", "panel", "keys",
	};
	fy_generic v, sub, bound, item, saved_item, cases, key;
	bool row_start, saved_in_each;
	const char *saved_each;
	long long saved_index, index;
	const char *s;
	char tag[192];
	struct fyai_buf lbuf, *saved_out;
	int rc, lcols, total, saved_cols, saved_left;

	if (!page_doc_shown(c, node))
		return 0;
	switch (page_doc_kind(node, kinds, 12)) {
	case PDN_KEYS:
		return page_doc_keys(c, fy_get(node, "keys", fy_invalid));
	case PDN_COLUMNS:
		sub = fy_get(node, "columns", fy_invalid);
		lcols = page_doc_extent(c, fy_get(sub, "left_cols",
						  fy_invalid), "cols");
		total = (int)fy_get(page_doc_lookup(c, "screen"), "cols", 80LL);
		saved_cols = c->cell_cols;
		saved_left = c->left_rows;
		/* The left cell is written aside: the right cell takes its
		 * height. */
		lbuf = (struct fyai_buf){0};
		saved_out = c->out;
		c->out = &lbuf;
		c->cell_cols = lcols;
		c->left_rows = 0;
		rc = page_doc_nodes(c, fy_get(sub, "left", fy_invalid));
		c->out = saved_out;
		if (!rc && lbuf.len && !c->check)
			c->left_rows = page_doc_measure(c, lbuf.data, lbuf.len,
							lcols);
		snprintf(tag, sizeof(tag),
			 "<fy-grid rows=\"fit\" cols=\"%d,*\" gap=\"1\">\n"
			 "<fy-cell row=\"0\" col=\"0\">\n\n", lcols);
		rc = rc || fyai_buf_append(c->out, tag) ||
		     (lbuf.len && fyai_buf_append(c->out, lbuf.data)) ||
		     fyai_buf_append(c->out,
			"</fy-cell>\n<fy-cell row=\"0\" col=\"1\">\n\n");
		c->cell_cols = total - lcols - 1;
		rc = rc || page_doc_nodes(c, fy_get(sub, "right", fy_invalid)) ||
		     fyai_buf_append(c->out, "</fy-cell>\n</fy-grid>\n\n");
		free(lbuf.data);
		c->cell_cols = saved_cols;
		c->left_rows = saved_left;
		return rc;
	case PDN_PANEL:
		sub = fy_get(node, "panel", fy_invalid);
		s = fy_get(sub, "id", "");
		if (!*s || !page_id_chars(s) || strchr(s, ':') || strchr(s, '/') ||
		    strlen(s) > FYTIM_PAGE_ID_MAX - 24)
			return page_doc_fail(c, "a panel has an invalid id '%s'", s);
		v = fy_get(sub, "type", fy_invalid);
		if (!fy_any_equal(v, "diff", "markdown"))
			return page_doc_fail(c, "panel '%s' has an unknown type", s);
		bound = page_doc_lookup(c, fy_get(sub, "source", ""));
		if (c->page && !fy_is_string(bound))
			return page_doc_fail(c, "panel '%s' has no text source", s);
		if (c->page && page_panel_bind(c->page, s,
			fy_equal(v, "diff") ? FYAI_PANEL_DIFF : FYAI_PANEL_MARKDOWN,
			bound, fy_get(sub, "focus", fy_get(sub, "id", fy_invalid))))
			return page_doc_fail(c, "cannot bind panel '%s'", s);
		snprintf(tag, sizeof(tag), "panel:%s", s);
		return page_slot(c->out, tag, page_doc_panel_rows(c,
			fy_get(sub, "rows", fy_invalid),
			fy_equal(v, "diff") ? FYAI_PANEL_DIFF : FYAI_PANEL_MARKDOWN,
			fy_castp(&bound, "")));
	case PDN_TIGHT:
		return fyai_buf_append(c->out, "<fy-tight>\n\n");
	case PDN_SLOT:
		sub = fy_get(node, "slot", fy_invalid);
		return page_slot(c->out, fy_get(sub, "id", ""),
				 (int)page_doc_int(c, fy_get(sub, "rows",
							fy_invalid)));
	case PDN_SWITCH:
		cases = fy_get(node, "cases", fy_invalid);
		if (!fy_is_mapping(cases))
			return page_doc_fail(c, "a switch has no cases");
		/* A check walks every case. */
		if (c->check) {
			fy_foreach_key_value(key, sub, cases) {
				rc = page_doc_case(c, sub, fy_castp(&key, ""));
				if (rc)
					return rc;
			}
			return 0;
		}
		/* One case, which the mode of the state names; none, when the
		 * state names no case. */
		v = fy_get(node, "switch", fy_invalid);
		bound = page_doc_lookup(c, fy_castp(&v, ""));
		sub = fy_get(cases, fy_castp(&bound, ""), fy_invalid);
		if (!fy_is_mapping(sub))
			return 0;
		return page_doc_case(c, sub, fy_castp(&bound, ""));
	case PDN_EACH:
		v = fy_get(node, "each", fy_invalid);
		bound = page_doc_lookup(c, fy_castp(&v, ""));
		if (!c->check && !fy_is_sequence(bound))
			return 0;
		saved_item = c->item;
		saved_in_each = c->in_each;
		saved_index = c->index;
		saved_each = c->each;
		c->each = fy_castp(&v, "");
		rc = 0;
		index = 0;
		if (c->check) {
			/* A check walks the body once, for an item that holds
			 * nothing. */
			c->item = fy_map_empty;
			c->in_each = true;
			c->index = 0;
			rc = page_doc_nodes(c, fy_get(node, "body", fy_invalid));
		} else {
			fy_foreach(item, bound) {
				c->item = item;
				c->in_each = true;
				c->index = index++;
				rc = page_doc_nodes(c, fy_get(node, "body",
							      fy_invalid));
				if (rc)
					break;
			}
		}
		c->item = saved_item;
		c->in_each = saved_in_each;
		c->index = saved_index;
		c->each = saved_each;
		return rc;
	case PDN_DROP:
		snprintf(tag, sizeof(tag), "<fy-drop order=\"%lld\">\n\n",
			 page_doc_int(c, fy_get(node, "drop", fy_invalid)));
		return fyai_buf_append(c->out, tag) ||
		       page_doc_nodes(c, fy_get(node, "body", fy_invalid)) ||
		       fyai_buf_append(c->out, "</fy-drop>\n\n");
	case PDN_PAGE:
		v = fy_get(node, "page", fy_invalid);
		if (c->depth >= PAGE_DOC_DEPTH_MAX)
			return page_doc_fail(c, "pages nest deeper than %d at "
					     "'%s'", PAGE_DOC_DEPTH_MAX,
					     fy_castp(&v, ""));
		sub = fy_get(c->pages, fy_castp(&v, ""), fy_invalid);
		if (!fy_is_sequence(sub))
			return page_doc_fail(c, "the page '%s' is not in pages",
					     fy_castp(&v, ""));
		c->depth++;
		c->area = fy_castp(&v, "");
		rc = page_doc_nodes(c, sub);
		c->depth--;
		return rc;
	case PDN_MARKUP:
		v = fy_get(node, "markup", fy_invalid);
		bound = page_doc_lookup(c, fy_castp(&v, ""));
		s = fy_castp(&bound, "");
		return *s ? fyai_buf_append(c->out, s) : 0;
	case PDN_ROW:
		row_start = true;
		return page_review_mark(c, false) ||
		       page_doc_items(c, fy_get(node, "row", fy_invalid),
				      &row_start) ||
		       fyai_buf_append(c->out, "\n\n");
	case PDN_BLANK:
		return page_review_mark(c, true) ||
		       fyai_buf_append(c->out, "<fy-space/>\n\n");
	default:
		return page_doc_fail(c, "a node is none of tight, slot, switch, "
				     "each, drop, page, markup, row, blank, columns, panel or keys");
	}
}

/* A node names the area of what it holds with its flag. */
static int page_doc_node(struct page_doc_ctx *c, fy_generic node)
{
	const char *saved = c->area;
	fy_generic flag = fy_get(node, "if", fy_invalid);
	int rc;

	if (fy_is_string(flag))
		c->area = fy_castp(&flag, "");
	rc = page_doc_node_body(c, node);
	c->area = saved;
	return rc;
}

static int page_doc_nodes(struct page_doc_ctx *c, fy_generic nodes)
{
	fy_generic node;
	int rc;

	if (!fy_is_sequence(nodes))
		return page_doc_fail(c, "a body is not a list of nodes");
	fy_foreach(node, nodes) {
		rc = page_doc_node(c, node);
		if (rc)
			return rc;
	}
	return 0;
}

/* Walk @doc with @state into @out; a check walks every branch. */
static int page_doc_walk(struct fyai_ctx *ctx, fy_generic doc,
			 fy_generic state,
			 const struct fyai_page_action *actions, size_t n,
			 struct fyai_buf *out,
			 struct fyai_page_keys *keys, bool check, bool review,
			 char *why, size_t why_size, struct fyai_page *page)
{
	struct page_doc_ctx c;

	if (why && why_size)
		why[0] = '\0';
	memset(&c, 0, sizeof(c));
	c.ctx = ctx;
	c.page = page;
	c.why = why;
	c.why_size = why_size;
	c.check = check;
	c.review = review;
	c.area = "page";
	if (!out || !fy_is_mapping(doc) || !fy_is_mapping(state))
		return page_doc_fail(&c, "the document is not a mapping");
	c.pages = fy_get(doc, "pages", fy_invalid);
	c.state = state;
	c.out = out;
	c.depth = 0;
	c.actions = actions;
	c.nactions = n;
	c.keys = keys;
	c.item = fy_invalid;
	c.in_each = false;
	c.index = 0;
	if (keys)
		keys->count = 0;
	/* A failure inside a row reaches here as the 1 of a `||`. */
	return page_doc_nodes(&c, fy_get(doc, "page", fy_invalid)) ? -1 : 0;
}

int fyai_page_transcribe(struct fyai_ctx *ctx, fy_generic doc,
			 fy_generic state,
			 const struct fyai_page_action *actions, size_t n,
			 struct fyai_buf *out,
			 struct fyai_page_keys *keys, bool review)
{
	return page_doc_walk(ctx, doc, state, actions, n, out, keys, false,
			     review, NULL, 0, NULL);
}

int fyai_page_check(fy_generic doc, const struct fyai_page_action *actions,
		    size_t n, char *why, size_t why_size)
{
	struct fyai_buf scratch = {0};
	int rc;

	rc = page_doc_walk(NULL, doc, fy_map_empty, actions, n, &scratch, NULL,
			   true, false, why, why_size, NULL);
	free(scratch.data);
	return rc;
}

static void page_load_why(char *why, size_t size, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

static void page_load_why(char *why, size_t size, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	page_why(why, size, fmt, ap);
	va_end(ap);
}

/* The embedded page schema, data/page.schema.yaml. */
#include "embedded_page_schema.inc"

fy_generic fyai_page_load(struct fy_generic_builder *gb, const char *path,
			  const struct fyai_page_action *actions, size_t n,
			  char *why, size_t why_size)
{
	fy_generic_sized_string text;
	fy_generic doc, schema, report;
	char reason[512];
	char *problems;

	if (why && why_size)
		why[0] = '\0';
	if (!gb || fy_str_empty(path)) {
		page_load_why(why, why_size, "no page document file is named");
		return fy_invalid;
	}
	if (access(path, R_OK)) {
		page_load_why(why, why_size, "cannot read %s: %s", path,
			      strerror(errno));
		return fy_invalid;
	}
	doc = fy_parse_file(gb, FYAI_YAML_PARSE_FLAGS | FYOPPF_COLLECT_DIAG,
			    path);
	if (!fy_is_mapping(doc)) {
		page_load_why(why, why_size,
			      "%s does not hold a YAML mapping", path);
		return fy_invalid;
	}
	text.data = (const char *)FYAI_EMBEDDED_PAGE_SCHEMA;
	text.size = FYAI_EMBEDDED_PAGE_SCHEMA_LEN;
	schema = fy_parse(gb, text,
			  FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
	if (!fy_is_mapping(schema)) {
		page_load_why(why, why_size, "the page schema does not parse");
		return fy_invalid;
	}
	report = fyai_schema_validate(gb, schema, doc);
	if (!fyai_schema_valid(report)) {
		problems = fyai_schema_report_string(report);
		page_load_why(why, why_size,
			      "%s does not match the page schema: %s", path,
			      problems ? problems : "no problem was reported");
		free(problems);
		return fy_invalid;
	}
	if (fyai_page_check(doc, actions, n, reason, sizeof(reason))) {
		page_load_why(why, why_size, "%s: %s", path,
			      reason[0] ? reason :
			      "the document does not transcribe");
		return fy_invalid;
	}
	return doc;
}

int fyai_page_check_embedded(char *why, size_t size)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	fy_generic_sized_string text;
	struct fy_generic_builder *gb;
	fy_generic schema, report;
	char *problems;
	int rc = -1;

	gb = fy_generic_builder_create(&cfg);
	if (!gb) {
		page_load_why(why, size, "cannot make a builder");
		return -1;
	}
	text.data = (const char *)FYAI_EMBEDDED_PAGE_SCHEMA;
	text.size = FYAI_EMBEDDED_PAGE_SCHEMA_LEN;
	schema = fy_parse(gb, text,
			  FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
	if (!fy_is_mapping(schema) || !fy_is_mapping(page_doc())) {
		page_load_why(why, size, "the page document or its schema do "
			      "not parse");
		goto out;
	}
	report = fyai_schema_validate(gb, schema, page_doc());
	if (!fyai_schema_valid(report)) {
		problems = fyai_schema_report_string(report);
		page_load_why(why, size, "the embedded page does not match the "
			      "page schema: %s",
			      problems ? problems : "no problem was reported");
		free(problems);
		goto out;
	}
	rc = 0;
out:
	fy_generic_builder_destroy(gb);
	return rc;
}

int fyai_page_source(const struct fyai_page_state *st,
		     struct fyai_buf *out)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	fy_generic doc;
	int rc;

	fyai_error_check(st ? fyai_page_state_ctx(st) : NULL, st && out, err_out,
			 "cannot build a page source without state and output");
	doc = page_doc();
	fyai_error_check(fyai_page_state_ctx(st), fy_is_mapping(doc), err_out,
			 "the embedded page document is not a mapping");
	gb = fy_generic_builder_create(&cfg);
	fyai_error_check(fyai_page_state_ctx(st), gb, err_out,
			 "cannot allocate the page source builder");
	rc = fyai_page_transcribe(fyai_page_state_ctx(st), doc,
				  fyai_page_state_generic(gb, st),
				  st->actions, st->nactions, out, st->keys,
				  st->review);
	fyai_error_check(fyai_page_state_ctx(st), !rc, err_free,
			 "cannot transcribe the embedded page document");
	fy_generic_builder_destroy(gb);
	return 0;

err_free:
	fy_generic_builder_destroy(gb);
err_out:
	return -1;
}

int fyai_page_view_for(int present)
{
	switch (present) {
	case FYAI_WORKPANE_PRESENT_FULL:
		return FYTIM_PAGE_VIEW_FULL;
	case FYAI_WORKPANE_PRESENT_OUTPUT:
		return FYTIM_PAGE_VIEW_SCREEN;
	default:
		/* The head says whose call it is; a tile granted nothing draws
		 * nothing whatever its view. */
		return FYTIM_PAGE_VIEW_HEAD;
	}
}

struct fyai_page *fyai_page_create(struct fyai_ctx *ctx,
				   const struct fyai_page_action *actions,
				   size_t n)
{
	return fyai_page_create_from(ctx, ctx->cfg->page_path, false, actions,
				     n);
}

struct fyai_page *fyai_page_create_from(struct fyai_ctx *ctx,
					const char *path, bool strict,
					const struct fyai_page_action *actions,
					size_t n)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_page *pg;
	fy_generic doc;
	char why[1024];

	pg = calloc(1, sizeof(*pg));
	fyai_error_check(ctx, pg, err_out, "cannot allocate the page");
	pg->ctx = ctx;
	pg->actions = actions;
	pg->nactions = n;
	pg->last_state = fy_invalid;
	pg->doc = page_doc();
	fyai_error_check(ctx, fy_is_mapping(pg->doc), err_free,
			 "cannot read the embedded page document");
	if (fy_str_empty(path))
		return pg;
	pg->doc_path = strdup(path);
	fyai_error_check(ctx, pg->doc_path, err_free,
			 "cannot keep the path of the page document");
	pg->doc_gb = fy_generic_builder_create(&cfg);
	fyai_error_check(ctx, pg->doc_gb, err_free,
			 "cannot make a builder for the page document");
	doc = fyai_page_load(pg->doc_gb, path, actions, n, why, sizeof(why));
	if (fy_is_mapping(doc)) {
		pg->doc = doc;
		return pg;
	}
	fyai_error_check(ctx, !strict, err_free,
			 "the page document %s is not used: %s", path, why);
	pg->rejected = strdup(why);
	fyai_error_check(ctx, pg->rejected, err_free,
			 "cannot keep why display/page is not used");
	fyai_warning(ctx, "display/page is not used: %s; the embedded page is "
		     "used", why);
	return pg;

err_free:
	fyai_page_destroy(pg);
err_out:
	return NULL;
}

/* Take the layout @l when its name is @want and it can stand here. */
static bool page_layout_take(const struct fyai_cfg *cfg, fy_generic l,
			     const char *want, int cols,
			     struct fyai_page_layout *lay)
{
	fy_generic pane = fy_get(l, "pane", fy_invalid);
	bool side = !strcmp(fy_get(pane, "place", "band"), "side");

	if (strcmp(fy_get(l, "name", ""), want))
		return false;
	snprintf(lay->name, sizeof(lay->name), "%s", want);
	lay->side = side;
	lay->pane_cols = cfg->work_panel_cols > 0 ? cfg->work_panel_cols :
			 (int)fy_get(pane, "cols", 0LL);
	lay->tile_rows = cfg->work_panel_rows > 0 ? cfg->work_panel_rows :
			 (int)fy_get(pane, "tile_rows", 0LL);
	return !side || (lay->pane_cols > 0 &&
			 lay->pane_cols <= cols - FYAI_PAGE_SIDE_MIN_COLS);
}

size_t fyai_page_layout_names(const struct fyai_page *pg,
			      void (*fn)(void *arg, const char *name),
			      void *arg)
{
	fy_generic layouts, l;
	const char *name;
	size_t n = 0;

	layouts = fy_get(pg ? pg->doc : page_doc(), "layouts", fy_invalid);
	fy_foreach(l, layouts) {
		name = fy_get(l, "name", "");
		if (*name) {
			fn(arg, name);
			n++;
		}
	}
	return n;
}

int fyai_page_layout(const struct fyai_page *pg, int cols, int rows,
		     struct fyai_page_layout *lay)
{
	const struct fyai_cfg *cfg = pg && fyai_page_ctx(pg) ? fyai_page_ctx(pg)->cfg : NULL;
	const char *mode = cfg && cfg->work_panels ? cfg->work_panels : "auto";
	fy_generic layouts, l, pane, name;
	const char *place, *want;
	bool side;

	memset(lay, 0, sizeof(*lay));
	memcpy(lay->name, "band", sizeof("band"));
	layouts = pg ? fy_get(pg->doc, "layouts", fy_invalid) : fy_invalid;
	if (!fy_is_sequence(layouts))
		return 0;
	/* A layout named by display/page_layout is taken at any size. */
	want = cfg && !fy_str_empty(cfg->page_layout) &&
	       strcmp(cfg->page_layout, "auto") ? cfg->page_layout : NULL;
	fy_foreach(l, layouts) {
		if (want && page_layout_take(cfg, l, want, cols, lay))
			return 0;
	}
	fy_foreach(l, layouts) {
		pane = fy_get(l, "pane", fy_invalid);
		place = fy_get(pane, "place", "band");
		side = !strcmp(place, "side");
		/* work_panels decides whether a side layout asks for its size. */
		if (side && !strcmp(mode, "off"))
			continue;
		if ((!side || strcmp(mode, "on")) &&
		    (cols < fy_get(l, "min_cols", 0LL) ||
		     rows < fy_get(l, "min_rows", 0LL)))
			continue;
		name = fy_get(l, "name", fy_invalid);
		if (!fy_is_string(name))
			return -1;
		snprintf(lay->name, sizeof(lay->name), "%s", fy_castp(&name, ""));
		lay->side = side;
		lay->pane_cols = cfg && cfg->work_panel_cols > 0 ?
				 cfg->work_panel_cols :
				 (int)fy_get(pane, "cols", 0LL);
		lay->tile_rows = cfg && cfg->work_panel_rows > 0 ?
				 cfg->work_panel_rows :
				 (int)fy_get(pane, "tile_rows", 0LL);
		/* A column that leaves the transcript no room is not used. */
		if (side && (lay->pane_cols < 1 ||
			     lay->pane_cols > cols - FYAI_PAGE_SIDE_MIN_COLS))
			continue;
		return 0;
	}
	memset(lay, 0, sizeof(*lay));
	snprintf(lay->name, sizeof(lay->name), "band");
	return 0;
}

const char *fyai_page_document_path(const struct fyai_page *pg)
{
	return pg ? pg->doc_path : NULL;
}

bool fyai_page_region(const struct fyai_page *pg, const char *id, int *rowp,
		      int *colp, int *heightp)
{
	size_t i;

	for (i = 0; pg && id && i < pg->last_nregions; i++) {
		if (pg->last_regions[i].act || strcmp(pg->last_regions[i].id, id))
			continue;
		*rowp = pg->last_regions[i].row;
		*colp = pg->last_regions[i].col;
		if (heightp)
			*heightp = pg->last_regions[i].height;
		return true;
	}
	return false;
}

struct fytim_surface *fyai_page_canvas(const struct fyai_page *pg)
{
	return pg ? pg->canvas : NULL;
}

void fyai_page_destroy(struct fyai_page *pg)
{
	if (!pg)
		return;
	/* The canvas is a band of the terminal library: the band stack would
	 * draw it once the page is gone. */
	if (pg->canvas)
		fytim_surface_close(pg->canvas);
	page_panels_prune(pg, true);
	fymd_renderer_destroy(pg->renderer);
	free(pg->source.data);
	free(pg->cells);
	free(pg->blank.data);
	if (pg->doc_gb)
		fy_generic_builder_destroy(pg->doc_gb);
	if (pg->frame_gb)
		fy_generic_builder_destroy(pg->frame_gb);
	free(pg->doc_path);
	free(pg->rejected);
	free(pg);
}

/* Rows of rendered text: its lines, and a last line without a newline. */
/* Draw styled text into cells; a link of the text links the cells. */
static int page_cells_text(struct fyai_page *pg, struct fytim_cell *grid,
			   int grid_rows, int grid_cols, int row, int col,
			   int width, int height, const char *text, size_t len)
{
	return fytim_cells_draw_text_links(grid, grid_rows, grid_cols, row, col,
					   width, height, text, len, pg->links);
}

/*
 * Give @n copied cells the ids of their links in the canvas table: an id of
 * a cell names the table of the surface it was drawn for.
 */
static void page_cells_relink(struct fyai_page *pg, struct fytim_cell *cells,
			      int n, const struct fytim_links *from)
{
	int i;

	for (i = 0; i < n; i++)
		if (cells[i].link)
			cells[i].link = fytim_links_add(pg->links,
					fytim_links_uri(from, cells[i].link));
}

static int page_count_rows(const char *text, size_t len)
{
	size_t i;
	int n = 0;

	for (i = 0; i < len; i++)
		n += text[i] == '\n';
	if (len && text[len - 1] != '\n')
		n++;
	return n;
}

/* The tile of the region @id, "@prefix:N", in @st, or NULL. */
static struct fyai_page_tile *page_tile_of(const struct fyai_page_state *st,
					   const char *id, const char *prefix)
{
	size_t len = strlen(prefix);
	unsigned long slot;
	char *end;
	int i;

	if (strncmp(id, prefix, len) || id[len] != ':')
		return NULL;
	slot = strtoul(id + len + 1, &end, 10);
	if (end == id + len + 1 || *end)
		return NULL;
	for (i = 0; i < st->ntiles; i++)
		if (st->tiles[i].slot == slot)
			return &st->tiles[i];
	return NULL;
}

/* The columns of the margin of @hd in a region @width wide. */
static struct fyai_chrome_frame page_tile_frame(const struct fyai_page_tile *t,
						int width)
{
	return fyai_chrome_frame(t->items,
				 fy_str_empty(t->margin) ? 0 : t->margin_cols,
				 width);
}

static int page_tile_margin(const struct fyai_page_tile *hd, int width)
{
	return page_tile_frame(hd, width).margin;
}

/*
 * Draw @hd into the cells of the region @r as the terminal library draws the
 * head of a tile: its margin at the left of each row it draws, the whole
 * region on the ground of the tile, and plain text dim as chrome. The margin
 * is chrome and draws dim under any styling of its own. Returns the rows
 * drawn, or -1.
 */
static int page_head_draw(struct fyai_page *pg, const struct fyai_page_tile *hd,
			  const struct fymd_region *r)
{
	struct fyai_ctx *ctx = fyai_page_tile_ctx(hd) ? fyai_page_tile_ctx(hd) : fyai_page_ctx(pg);
	const char *text = hd->rows, *margin;
	int mc, n, row, rc;

	mc = page_tile_margin(hd, r->width);
	if (!strchr(text, '\x1b'))
		text = fy_sprintfa("\x1b[2m%s", text);
	n = page_cells_text(pg, pg->cells, pg->cells_rows, pg->cells_cols,
			    (int)r->row, r->col + mc, r->width - mc,
			    r->height, text, strlen(text));
	fyai_error_check(ctx, n >= 0, err_out,
			 "cannot draw the head of tile %u", hd->slot);
	if (mc > 0) {
		margin = fy_sprintfa("\x1b[2m%s", hd->margin);
		for (row = 0; row < n; row++) {
			rc = page_cells_text(pg, pg->cells, pg->cells_rows,
					     pg->cells_cols,
					     (int)r->row + row, r->col, mc,
					     1, margin, strlen(margin));
			fyai_error_check(ctx, rc >= 0, err_out,
					 "cannot draw the head margin of tile %u",
					 hd->slot);
		}
	}
	rc = fytim_cells_ground(pg->cells, pg->cells_rows, pg->cells_cols,
				(int)r->row, r->col, r->width, r->height,
				hd->ground);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot fill the head ground of tile %u", hd->slot);
	return n;

err_out:
	return -1;
}

/*
 * Add the acts of @hd, drawn in the region @r, to @regions from *@np. An act
 * is named for its tile, "tile:N:act", because the page is one component.
 */
static int page_head_acts(struct fyai_page *pg,
			   const struct fyai_page_tile *hd,
			   const struct fymd_region *r,
			   struct fytim_page_region *regions, size_t *np)
{
	const struct markdown_region *a;
	const char *name;
	int col, width, right, rc;
	size_t i;

	right = r->col + r->width;
	for (i = 0; i < hd->nacts && *np < FYTIM_PAGE_REGIONS_MAX; i++) {
		a = &hd->acts[i];
		if (!a->id || a->row >= (size_t)r->height || a->width < 1)
			continue;
		col = r->col + page_tile_margin(hd, r->width) + a->col;
		if (col >= right)
			continue;
		width = a->width < right - col ? a->width : right - col;
		name = strncmp(a->id, "tile:", 5) ? a->id : a->id + 5;
		rc = snprintf(pg->act_ids[*np], sizeof(pg->act_ids[*np]),
			      "tile:%u:%s", hd->slot, name);
		fyai_error_check(fyai_page_ctx(pg), rc >= 0 &&
				 (size_t)rc < sizeof(pg->act_ids[*np]), err_out,
				 "cannot format an action of tile %u", hd->slot);
		regions[*np].id = pg->act_ids[*np];
		regions[*np].kind = FYTIM_PAGE_ACT;
		regions[*np].row = (int)r->row + (int)a->row;
		regions[*np].col = col;
		regions[*np].width = width;
		regions[*np].height = 1;
		(*np)++;
	}
	return 0;

err_out:
	return -1;
}

/* Return the theme style for tile controls, or NULL if unset. */
static const char *page_control_sgr(const struct fyai_page_state *st)
{
	return st->control_chrome;
}

/*
 * Add actions for the scroll bar in the last column of @r. The end cells
 * scroll one row; cells above or below the midpoint scroll one page.
 */
static int page_bar_acts(struct fyai_page *pg, const struct fyai_page_tile *t,
			 const struct fymd_region *r,
			 struct fytim_page_region *regions, size_t *np)
{
	const char *name;
	int row, rows, rc;

	if (t->present != FYAI_WORKPANE_PRESENT_FULL &&
	    t->present != FYAI_WORKPANE_PRESENT_OUTPUT)
		return 0;
	if (!page_tile_frame(t, r->width).bar)
		return 0;
	if (t->band && !t->overflow)
		return 0;
	rows = t->granted_rows;
	for (row = 0; row < rows && *np < FYTIM_PAGE_REGIONS_MAX; row++) {
		if (rows >= 3 && row == 0)
			name = "scroll-up";
		else if (rows >= 3 && row == rows - 1)
			name = "scroll-down";
		else
			name = row < rows / 2 ? "page-up" : "page-down";
		rc = snprintf(pg->act_ids[*np], sizeof(pg->act_ids[*np]),
			      "tile:%u:%s", t->slot, name);
		fyai_error_check(fyai_page_ctx(pg), rc >= 0 &&
				 (size_t)rc < sizeof(pg->act_ids[*np]), err_out,
				 "cannot format the scroll bar of tile %u",
				 t->slot);
		regions[*np].id = pg->act_ids[*np];
		regions[*np].kind = FYTIM_PAGE_ACT;
		regions[*np].row = (int)r->row + t->bar_top + row;
		regions[*np].col = r->col + r->width - 1;
		regions[*np].width = 1;
		regions[*np].height = 1;
		(*np)++;
	}
	return 0;

err_out:
	return -1;
}

/*
 * Draw the screen of @t into the cells of the region @r as the terminal
 * library draws a surface: its last rows when the region is short, the margin
 * at the left of each row, and the cells on the ground of the tile with the
 * cursor reversed. If @bar is set, draw the scroll bar in the final column;
 * that column is excluded from the terminal grant. Use @bar for the track and
 * @control for the arrows and thumb. A header-only tile keeps its grant but
 * does not draw its screen. Return 0 on success or -1 on failure.
 */
static int page_screen_draw(struct fyai_page *pg, struct fyai_page_tile *t,
			    const struct fymd_region *r, bool truecolor,
			    const char *bar, const char *control)
{
	struct fyai_ctx *ctx = fyai_page_tile_ctx(t) ? fyai_page_tile_ctx(t) : fyai_page_ctx(pg);
	const struct fytim_cell *src;
	struct fytim_cell *dst;
	struct fyai_chrome_frame frame;
	const char *margin = NULL;
	int grid_rows = 0, grid_cols = 0, crow = 0, ccol = 0;
	int rows, first, row, y, x, mc, bc, n, rc;
	bool cursor = false;

	rows = t->content_rows < r->height ? t->content_rows : r->height;
	if (rows < 1)
		rows = 1;
	frame = page_tile_frame(t, r->width);
	mc = frame.margin;
	bc = bar ? frame.bar : 0;
	t->granted_rows = rows;
	t->granted_cols = r->width - mc - bc;
	if (t->present == FYAI_WORKPANE_PRESENT_HEAD ||
	    t->present == FYAI_WORKPANE_PRESENT_HIDDEN)
		return 0;
	rc = fytim_surface_size(t->surface, &grid_rows, &grid_cols);
	fyai_error_check(ctx, rc == FYTIM_OK, err_out,
			 "cannot read the size of tile %u", t->slot);
	rc = fytim_surface_cursor(t->surface, &crow, &ccol, &cursor);
	fyai_error_check(ctx, rc == FYTIM_OK, err_out,
			 "cannot read the cursor of tile %u", t->slot);
	/* The ground of the tile, where the grid does not cover it too. */
	rc = fytim_cells_ground(pg->cells, pg->cells_rows, pg->cells_cols,
				(int)r->row, r->col, r->width, rows, t->ground);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot fill the ground of tile %u", t->slot);
	if (mc > 0)
		margin = fy_sprintfa("\x1b[2m%s", t->margin);
	first = grid_rows > rows ? grid_rows - rows : 0;
	for (row = first, y = (int)r->row; row < grid_rows && y < pg->cells_rows;
	     row++, y++) {
		if (mc > 0) {
			n = page_cells_text(pg, pg->cells, pg->cells_rows,
					    pg->cells_cols, y, r->col, mc, 1,
					    margin, strlen(margin));
			rc = fytim_cells_ground(pg->cells, pg->cells_rows,
						pg->cells_cols, y, r->col, mc, 1,
						t->ground);
			fyai_error_check(ctx, n >= 0, err_out,
					 "cannot draw the margin of tile %u", t->slot);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot fill the margin of tile %u", t->slot);
		}
		src = fytim_surface_row(t->surface, row);
		x = r->col + mc;
		n = grid_cols < t->granted_cols ? grid_cols : t->granted_cols;
		if (n > pg->cells_cols - x)
			n = pg->cells_cols - x;
		if (!src || n < 1)
			continue;
		dst = &pg->cells[(size_t)y * (size_t)pg->cells_cols + (size_t)x];
		memcpy(dst, src, (size_t)n * sizeof(*dst));
		page_cells_relink(pg, dst, n, fytim_surface_links(t->surface));
		/* A wide glyph cut at the edge is not drawn half. */
		if (dst[n - 1].width > 1) {
			memset(dst[n - 1].chars, 0, sizeof(dst[n - 1].chars));
			dst[n - 1].width = 1;
		}
		rc = fytim_cells_wash(pg->cells, pg->cells_rows, pg->cells_cols,
				      y, x, n, 1, t->ground, t->mix, truecolor);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot apply the ground of tile %u", t->slot);
		/* The cursor is the one cell that is not on the ground. */
		if (cursor && row == crow && ccol >= 0 && ccol < n)
			dst[ccol].attrs ^= FYTIM_ATTR_REVERSE;
	}
	if (bc) {
		n = fytim_cells_draw_scroll_bar(pg->cells, pg->cells_rows,
						pg->cells_cols, (int)r->row,
						r->col + r->width - 1, rows,
						t->surface, true, bar, control);
		fyai_error_check(ctx, n >= 0, err_out,
				 "cannot draw the scroll bar of tile %u", t->slot);
		rc = fytim_cells_wash(pg->cells, pg->cells_rows, pg->cells_cols,
				      (int)r->row, r->col + r->width - 1, 1, rows,
				      t->ground, t->mix, truecolor);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot apply the ground to the scroll bar of tile %u",
				 t->slot);
	}
	return 0;

err_out:
	return -1;
}

/* Rows of chrome text: one for each of its lines, and none for NULL. */
static int page_chrome_rows(const char *s)
{
	int n = 1;

	if (!s)
		return 0;
	for (; *s; s++)
		n += *s == '\n';
	return n;
}

/* A full-width rule of @width columns on the row @y, in @chrome. */
static int page_rule_draw(struct fyai_page *pg, int y, int x, int width,
			  const char *chrome)
{
	struct fyai_buf rule = {0};
	int i, n, rc;

	rc = fyai_buf_append(&rule, chrome);
	fyai_error_check(fyai_page_ctx(pg), !rc, err_out,
			 "cannot write the page rule style");
	for (i = 0; i < width; i++) {
		rc = fyai_buf_append(&rule, "\xe2\x94\x80");
		fyai_error_check(fyai_page_ctx(pg), !rc, err_out,
				 "cannot write column %d of the page rule", i);
	}
	n = page_cells_text(pg, pg->cells, pg->cells_rows, pg->cells_cols, y,
			    x, width, 1, rule.data, rule.len);
	fyai_error_check(fyai_page_ctx(pg), n >= 0, err_out,
			 "cannot draw the page rule");
	free(rule.data);
	return 0;

err_out:
	free(rule.data);
	return -1;
}

/*
 * Draw the tile of text @t into the cells of the region @r as the terminal
 * library draws a tile of a work band: the top chrome, the last rows of the
 * content that fit, and the bottom chrome. A short region sheds the top rows
 * first, then the bottom, then the content. An empty chrome slot is a rule.
 * Chrome that carries no styling of its own draws in @chrome; the bottom
 * always does. Sets the grant of @t and returns 0, or -1.
 */
static int page_text_draw(struct fyai_page *pg, struct fyai_page_tile *t,
			  const struct fymd_region *r, const char *chrome,
			  const char *control)
{
	const char *content, *top, *bottom, *p, *nl, *base;
	struct fyai_chrome_frame frame;
	struct fyai_buf bar = {0};
	enum fyai_chrome_bar_part part;
	const char *style;
	int lines = 0, rows, top_rows, bottom_rows, max, y, skip, n, i, rc;

	content = fytim_workband_content(t->band, &lines);
	top = fytim_workband_top(t->band);
	bottom = fytim_workband_bottom(t->band);
	max = fytim_workband_max_rows(t->band);
	rows = lines;
	if (rows < 1)
		rows = top || bottom ? 0 : 1;
	if (max > 0 && rows > max)
		rows = max;
	top_rows = page_chrome_rows(top);
	bottom_rows = page_chrome_rows(bottom);
	while (top_rows + rows + bottom_rows > r->height) {
		if (top_rows)
			top_rows--;
		else if (bottom_rows)
			bottom_rows = 0;
		else
			rows--;
	}
	/* The column of the scroll bar is taken from the rows of text, so they
	 * are made at the width that is left. */
	frame = fyai_chrome_frame(t->items, 0, r->width);
	t->granted_rows = rows;
	t->granted_cols = frame.body;
	t->overflow = frame.bar && lines > rows;
	y = (int)r->row;

	if (top_rows > 0 && !*top) {
		if (page_rule_draw(pg, y, r->col, r->width, chrome))
			return -1;
		top_rows = 1;
	} else if (top_rows > 0) {
		/* Each row of chrome starts from its base, as the library draws
		 * them one by one. */
		base = strchr(top, '\x1b') ? "" : chrome;
		for (p = top, i = 0; i < top_rows; i++) {
			nl = strchr(p, '\n');
			n = page_cells_text(pg, pg->cells, pg->cells_rows,
				pg->cells_cols, y + i, r->col, r->width, 1,
				fy_sprintfa("%s%.*s", base,
					    (int)(nl ? nl - p : (long)strlen(p)), p),
				strlen(base) + (size_t)(nl ? nl - p : (long)strlen(p)));
			if (n < 0)
				return -1;
			if (!nl)
				break;
			p = nl + 1;
		}
	}
	y += top_rows;
	t->bar_top = top_rows;

	if (rows > 0 && content && *content) {
		skip = lines - rows;
		if (t->scrolled && t->scroll_top < skip)
			skip = t->scroll_top < 0 ? 0 : t->scroll_top;
		for (p = content; skip > 0 && p; skip--) {
			p = strchr(p, '\n');
			if (p)
				p++;
		}
		if (p) {
			n = page_cells_text(pg, pg->cells, pg->cells_rows,
					    pg->cells_cols, y, r->col,
					    frame.body, rows, p, strlen(p));
			if (n < 0)
				return -1;
		}
	}
	if (t->overflow) {
		skip = lines - rows;
		if (t->scrolled && t->scroll_top < skip)
			skip = t->scroll_top < 0 ? 0 : t->scroll_top;
		for (i = 0; i < rows; i++) {
			part = fyai_chrome_bar_part(lines, skip, rows, rows,
						    true, i);
			style = part == FYAI_CHROME_BAR_TRACK ? chrome : control;
			rc = fyai_buf_append(&bar,
				fy_sprintfa("%s%s\x1b[0m\n", style ? style : "",
					    fyai_chrome_bar_glyph(part)));
			fyai_error_check(fyai_page_ctx(pg), !rc, bar_err,
					 "cannot write the scroll bar of tile %u",
					 t->slot);
		}
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, y, r->col + r->width - 1,
				    1, rows, bar.data, bar.len);
		fyai_error_check(fyai_page_ctx(pg), n >= 0, bar_err,
				 "cannot draw the scroll bar of tile %u", t->slot);
	}
	free(bar.data);
	bar.data = NULL;
	y += rows;

	if (bottom_rows > 0 && !*bottom)
		return page_rule_draw(pg, y, r->col, r->width, chrome);
	if (bottom_rows > 0) {
		p = fy_sprintfa("%s%s", chrome, bottom);
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, y, r->col, r->width,
				    bottom_rows, p, strlen(p));
		if (n < 0)
			return -1;
	}
	return 0;

bar_err:
	free(bar.data);
	return -1;
}

/*
 * Draw the rendered rows of the page and the tiles of @st in their regions
 * @fr into its grid of cells, and publish them to the canvas, opened and
 * sized to @nrows by @cols as needed.
 */
/* The @nlines rendered @lines of a view, from the top of its region. */
static int page_lines_draw(struct fyai_page *pg, const char *const *lines,
			   int nlines, const struct fymd_region *r)
{
	const char *line;
	int y, n;

	for (y = 0; y < (int)r->height && y < nlines; y++) {
		line = lines[y] ? lines[y] : "";
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, (int)r->row + y, r->col,
				    r->width, 1, line, strlen(line));
		if (n < 0)
			return -1;
	}
	return 0;
}

/*
 * The header row in its region @r, as the band stack draws it: the rendered
 * row and the time of the running turn, in the heading style of the theme,
 * cut at the edge of the region. The band stack ends a row that carries SGR
 * in an ellipsis, and stops a plain row at the edge; a plain row is drawn one
 * column wider, so its ellipsis falls outside the region.
 */
static int page_header_draw(struct fyai_page *pg,
			    const struct fyai_page_state *st,
			    const struct fymd_region *r)
{
	struct fytim_cell *row, *at;
	struct fymd_region narrow;
	const char *text, *styled;
	bool plain;
	int n;

	if (r->height < 1 || r->width < 1 || r->col >= pg->cells_cols ||
	    (int)r->row >= pg->cells_rows)
		return 0;
	/* Reserve one blank column between the header and right panel. */
	if (!fy_str_empty(st->header_right) && st->header_right_cols > 0 &&
	    st->header_right_cols < r->width) {
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, (int)r->row,
				    r->col + r->width - st->header_right_cols,
				    st->header_right_cols, 1,
				    st->header_right,
				    strlen(st->header_right));
		if (n < 0)
			return -1;
		narrow = *r;
		narrow.width = r->width - st->header_right_cols - 1;
		r = &narrow;
		if (r->width < 1)
			return 0;
	}
	if (fy_str_empty(st->header_row) && fy_str_empty(st->elapsed))
		return 0;
	text = fy_sprintfa("%s%s", st->header_row ? st->header_row : "",
			   st->elapsed ? st->elapsed : "");
	styled = fy_sprintfa("%s%s%s", st->header_on ? st->header_on : "",
			     text, st->header_off ? st->header_off : "");
	plain = !strchr(text, '\x1b');
	at = &pg->cells[(size_t)r->row * (size_t)pg->cells_cols + r->col];
	if (r->width > pg->cells_cols - r->col)
		return -1;
	if (!plain) {
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, (int)r->row, r->col,
				    r->width, 1, styled, strlen(styled));
		return n < 0 ? -1 : 0;
	}
	row = calloc((size_t)r->width + 1, sizeof(*row));
	if (!row)
		return -1;
	memcpy(row, at, (size_t)r->width * sizeof(*row));
	row[r->width] = row[r->width - 1];
	n = page_cells_text(pg, row, 1, r->width + 1, 0, 0, r->width + 1, 1,
			    styled, strlen(styled));
	if (n >= 0)
		memcpy(at, row, (size_t)r->width * sizeof(*row));
	free(row);
	return n < 0 ? -1 : 0;
}

/* The activity mark without its SGR, padded with spaces to @cols columns. */
static int page_status_gutter(struct fyai_buf *out, const char *activity,
			      int cols)
{
	struct fyai_buf mark = {0};
	bool row_start = true;
	int width = 0, rc;

	if (cols < 1)
		return 0;
	rc = page_append_text(&mark, activity, &row_start);
	if (!rc && mark.data)
		width = (int)fymd_str_width(mark.data, mark.len);
	if (width < 0 || width > cols)
		width = 0;
	if (!rc && width)
		rc = fyai_buf_append(out, mark.data);
	for (; !rc && width < cols; width++)
		rc = fyai_buf_append(out, " ");
	free(mark.data);
	return rc;
}

int fyai_page_status_row(const struct fyai_page_state *st,
			 struct fyai_buf *out)
{
	const char *text;
	size_t start;
	int rc;

	text = st->status_row ? st->status_row : "";
	while (*text == ' ' || *text == '\t')
		text++;
	rc = page_status_gutter(out, st->activity, st->gutter_cols);
	if (rc || !*text)
		return rc;
	rc = fyai_buf_append(out, st->status_on ? st->status_on : "");
	start = out->len;
	if (!rc)
		rc = fyai_buf_append(out, text);
	for (; !rc && start < out->len; start++)
		if (out->data[start] == '\n' || out->data[start] == '\r')
			out->data[start] = ' ';
	if (!rc)
		rc = fyai_buf_append(out, st->status_off ? st->status_off : "");
	return rc;
}

/*
 * Draw the status row into region @r, clipped at the right edge like the
 * header. Rendering it as page markup would wrap onto a second row.
 */
static int page_status_draw(struct fyai_page *pg,
			    const struct fyai_page_state *st,
			    const struct fymd_region *r)
{
	struct fyai_buf row = {0};
	int n = 0, rc;

	if (r->height < 1 || r->width < 1 || r->col >= pg->cells_cols ||
	    (int)r->row >= pg->cells_rows)
		return 0;
	rc = fyai_page_status_row(st, &row);
	if (!rc && row.len)
		n = page_cells_text(pg, pg->cells, pg->cells_rows,
				    pg->cells_cols, (int)r->row, r->col,
				    r->width, 1, row.data, row.len);
	free(row.data);
	return rc || n < 0 ? -1 : 0;
}

static int page_panel_draw(struct fyai_page *pg, struct page_panel *p,
			   const struct fyai_page_state *st,
			   const struct fymd_region *r, bool truecolor)
{
	enum fyai_chrome_bar_part part;
	const char *text, *style;
	int rc, y, total, top, rows;

	if (r->width < 2 || r->height < 1)
		return 0;
	rc = fyai_panel_update(p->view, fy_castp(&p->source, ""),
			       r->width - 1, (int)r->height);
	if (rc)
		return rc;
	text = fyai_panel_text(p->view);
	rc = page_cells_text(pg, pg->cells, pg->cells_rows, pg->cells_cols,
		(int)r->row, r->col, r->width - 1, (int)r->height,
		text, strlen(text));
	if (rc < 0)
		return -1;
	fyai_panel_extent(p->view, &total, &top, &rows);
	for (y = 0; y < rows; y++) {
		part = fyai_chrome_bar_part(total, top, rows, rows, true, y);
		style = part == FYAI_CHROME_BAR_TRACK ?
			st->band_chrome : st->control_chrome;
		text = fy_sprintfa("%s%s", style ? style : "",
				  fyai_chrome_bar_glyph(part));
		rc = page_cells_text(pg, pg->cells, pg->cells_rows,
			pg->cells_cols, (int)r->row + y,
			r->col + r->width - 1, 1, 1, text, strlen(text));
		if (rc < 0)
			return -1;
	}
	if (!fy_str_empty(st->input_focus) &&
	    !strcmp(st->input_focus, fy_castp(&p->focus, "")))
		return fyai_chrome_focus_cells(fyai_page_ctx(pg), pg->cells,
			pg->cells_rows, pg->cells_cols, (int)r->row, r->col,
			r->width, (int)r->height, truecolor);
	return 0;
}

static int page_canvas(struct fyai_page *pg, struct fytim *ft,
		       struct fyai_page_state *st,
		       const struct fymd_region *fr, size_t count,
		       const char *rows, size_t len, int nrows, int cols)
{
	struct fyai_ctx *ctx = fyai_page_ctx(pg);
	struct fyai_page_tile *t;
	struct fytim_cell *cells;
	struct fytim_cell ground = {
		.fg = FYTIM_COLOR_DEFAULT,
		.bg = FYTIM_COLOR_DEFAULT,
		.width = 1,
	};
	char sgr[64];
	size_t need, i;
	bool truecolor;
	int r, n, rc;

	if (nrows < 1 || cols < 1)
		return 0;
	if (!pg->canvas) {
		pg->canvas = fytim_surface_open(ft, nrows, cols);
		fyai_error_check(ctx, pg->canvas, err_out,
				 "cannot open the page canvas");
		rc = fytim_surface_set_max_rows(pg->canvas, 0);
		fyai_error_check(ctx, rc == FYTIM_OK, err_out,
				 "cannot remove the page canvas row limit");
		rc = fytim_surface_set_cursor(pg->canvas, 0, 0, false);
		fyai_error_check(ctx, rc == FYTIM_OK, err_out,
				 "cannot hide the page canvas cursor");
		rc = fytim_surface_bind(pg->canvas, "canvas");
		fyai_error_check(ctx, rc == FYTIM_OK, err_out,
				 "cannot bind the page canvas to its slot");
	} else if (pg->cells_rows != nrows || pg->cells_cols != cols) {
		rc = fytim_surface_resize(pg->canvas, nrows, cols);
		fyai_error_check(ctx, rc == FYTIM_OK,
				 err_out, "cannot size the page canvas to %dx%d",
				 cols, nrows);
	}
	need = (size_t)nrows * (size_t)cols;
	if (need > pg->cells_alloc) {
		cells = realloc(pg->cells, need * sizeof(*cells));
		fyai_error_check(ctx, cells, err_out,
				 "cannot allocate the page cells");
		pg->cells = cells;
		pg->cells_alloc = need;
	}
	pg->cells_rows = nrows;
	pg->cells_cols = cols;
	/* Every row of the canvas is drawn again, so its links are too. */
	pg->links = fytim_surface_links(pg->canvas);
	fyai_error_check(ctx, pg->links, err_out,
			 "cannot make the links of the page canvas");
	fytim_links_clear(pg->links);
	memset(pg->cells, 0, need * sizeof(*pg->cells));
	for (i = 0; i < need; i++) {
		pg->cells[i].fg = FYTIM_COLOR_DEFAULT;
		pg->cells[i].bg = FYTIM_COLOR_DEFAULT;
		pg->cells[i].width = 1;
	}
	n = page_cells_text(pg, pg->cells, nrows, cols, 0, 0, cols, nrows,
			    rows, len);
	fyai_error_check(ctx, n >= 0, err_out,
			 "cannot draw the page rows into cells");
	truecolor = fytim_truecolor(ft);
	for (i = 0; i < count; i++) {
		if (fr[i].kind != FYMD_REGION_SLOT)
			continue;
		if (!strcmp(fr[i].id, "header")) {
			rc = page_header_draw(pg, st, &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the header into cells");
		}
		if (!strcmp(fr[i].id, "status.row")) {
			rc = page_status_draw(pg, st, &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the status into cells");
		}
		if (!strcmp(fr[i].id, "transcript")) {
			if (st->transcript_lines) {
				rc = page_lines_draw(pg, st->transcript_lines,
						     st->transcript_nlines, &fr[i]);
				fyai_error_check(ctx, !rc, err_out,
					"cannot draw the transcript into cells");
			}
		}
		if (!strcmp(fr[i].id, "popup") && st->popup_lines) {
			rc = page_lines_draw(pg, st->popup_lines,
					     st->popup_nlines, &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the popup into cells");
		}
		if (!strcmp(fr[i].id, "preview") && st->ask &&
		    st->ask->preview) {
			rc = page_lines_draw(pg, st->ask->preview,
					     st->ask->npreview, &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the preview into cells");
		}
		if (!strncmp(fr[i].id, "panel:", 6)) {
			struct page_panel *panel = page_panel_find(pg, fr[i].id + 6);

			if (!panel || !panel->active)
				continue;
			rc = page_panel_draw(pg, panel, st, &fr[i], truecolor);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw panel '%s'", panel->id);
		}
		if (!strcmp(fr[i].id, "log") && st->log_lines) {
			rc = page_lines_draw(pg, st->log_lines, st->log_nlines,
					     &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the log into cells");
		}
		if (!strcmp(fr[i].id, "note") && st->note_lines) {
			rc = page_lines_draw(pg, st->note_lines,
					     st->note_nlines, &fr[i]);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the result into cells");
		}
		t = page_tile_of(st, fr[i].id, "head");
		if (t && t->rows) {
			n = page_head_draw(pg, t, &fr[i]);
			fyai_error_check(ctx, n >= 0, err_out,
					 "cannot draw the head of tile %u into cells",
					 t->slot);
		}
		t = page_tile_of(st, fr[i].id, "screen");
		if (t && t->surface) {
			rc = page_screen_draw(pg, t, &fr[i], truecolor,
					      fy_sprintfa("\x1b[2m%s",
							  st->band_chrome ?
							  st->band_chrome : ""),
					      page_control_sgr(st));
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the screen of tile %u into cells",
					 t->slot);
		}
		t = page_tile_of(st, fr[i].id, "text");
		if (t && t->band) {
			rc = page_text_draw(pg, t, &fr[i],
					    fy_sprintfa("\x1b[2m%s",
							st->band_chrome ?
							st->band_chrome : ""),
					    page_control_sgr(st));
			fyai_error_check(ctx, !rc, err_out,
					 "cannot draw the text of tile %u into cells",
					 t->slot);
		}
	}
	n = markdown_fullscreen_ground_sgr(ctx->cfg, sgr, sizeof(sgr) - 1);
	if (n > 0) {
		sgr[n++] = ' ';
		rc = fytim_cells_draw_text(&ground, 1, 1, 0, 0, 1, 1, sgr, n);
		fyai_error_check(ctx, rc >= 0, err_out,
				 "cannot read the fullscreen palette ground");
		/* Explicit colours and attributes belong to their content. */
		for (i = 0; i < need; i++) {
			if (pg->cells[i].bg == FYTIM_COLOR_DEFAULT)
				pg->cells[i].bg = ground.bg;
			if (pg->cells[i].fg == FYTIM_COLOR_DEFAULT)
				pg->cells[i].fg = ground.fg;
		}
	}
	if (st->review) {
		rc = fyai_page_review_paint(ctx->cfg, pg->cells, nrows, cols,
					    fr, count);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot paint the areas of the page review");
	}
	for (r = 0; r < nrows; r++) {
		n = fytim_surface_put_row(pg->canvas, r,
					  &pg->cells[(size_t)r * (size_t)cols],
					  cols);
		fyai_error_check(ctx, n == FYTIM_OK, err_out,
				 "cannot publish row %d of the page canvas", r);
	}
	return 0;

err_out:
	return -1;
}

/* The page places its rows itself: no document margin. */
static const char *page_no_margin(void *userdata, size_t row)
{
	(void)userdata;
	(void)row;
	return "";
}

static int page_renderer(struct fyai_page *pg, int cols)
{
	struct fyai_ctx *ctx = fyai_page_ctx(pg);
	struct fymd_renderer_cfg rcfg;
	int margin_cols = markdown_gutter_cols(ctx->cfg);

	if (pg->renderer && pg->cols == cols && pg->margin_cols == margin_cols)
		return 0;
	fymd_renderer_destroy(pg->renderer);
	markdown_renderer_cfg(ctx->cfg, &rcfg,
			      markdown_color_enabled(ctx->cfg->color),
			      ctx->cfg->theme_variant, FYMD_RF_UI);
	/* Give the renderer's theme margin back to the page width. */
	rcfg.width = cols + margin_cols;
	/* The header and the status carry the SGR pairs of the theme. */
	rcfg.sgr_input = FYMD_SGR_SAFE;
	pg->renderer = markdown_renderer_new(ctx->cfg, &rcfg);
	pg->cols = pg->renderer ? cols : 0;
	pg->margin_cols = pg->renderer ? margin_cols : 0;
	fyai_error_check(ctx, pg->renderer, err_out,
			 "cannot create the page renderer at %d columns", cols);
	return 0;

err_out:
	return -1;
}

int fyai_page_fit_document(struct fyai_page *pg, struct fyai_page_state *st,
			   int cols, int height)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	struct fyai_page_state base = *st;
	struct fyai_buf source = {0};
	size_t rows;
	int rc, left, framing;

	if (height <= 0)
		return 0;
	base.pane_rows = base.transcript_rows = 0;
	base.pane_source = NULL;
	base.pane_side = false;
	base.keys = NULL;
	framing = fyai_page_chrome_rows(st) - fyai_page_chrome_rows(&base);
	gb = fy_generic_builder_create(&cfg);
	if (!gb)
		return -1;
	rc = fyai_page_transcribe(fyai_page_ctx(pg), pg->doc,
		fyai_page_state_generic(gb, &base), st->actions, st->nactions,
		&source, NULL, st->review);
	if (!rc)
		rc = page_renderer(pg, cols);
	if (!rc)
		rc = fymd_renderer_set_height(pg->renderer, 0);
	if (!rc)
		rc = fymd_measure_rows_with_margins(pg->renderer,
			source.data, source.len, page_no_margin, NULL, &rows);
	free(source.data);
	fy_generic_builder_destroy(gb);
	if (rc)
		return -1;
	left = height - (int)rows - framing;
	if (left < 0)
		left = 0;
	if (st->pane_rows > left)
		st->pane_rows = left;
	left -= st->pane_rows;
	st->transcript_rows = left;
	return 0;
}

int fyai_page_publish(struct fyai_page *pg, struct fytim *ft,
		      struct fyai_page_state *st, int cols, int rows)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fytim_page_region regions[FYTIM_PAGE_REGIONS_MAX];
	struct fyai_page_tile *t;
	struct page_panel *panel;
	const struct fymd_region *fr;
	struct fyai_ctx *ctx;
	enum fytim_result res;
	char *out = NULL;
	size_t len = 0, count = 0, i, j, n = 0, tiles = 0;
	int rc, nrows, r;

	if (!pg || !ft || !st)
		return -1;
	ctx = fyai_page_ctx(pg);
	st->screen_cols = cols;
	st->screen_rows = rows;
	for (panel = pg->panels; panel; panel = panel->next)
		panel->active = false;
	/* A tile the page places nowhere is granted nothing. */
	for (r = 0; r < st->ntiles; r++)
		st->tiles[r].granted_rows = st->tiles[r].granted_cols = 0;
	pg->source.len = 0;
	/* The state of the frame stays in its builder until the next frame,
	 * so /page can show it. */
	pg->last_state = fy_invalid;
	if (pg->frame_gb)
		fy_generic_builder_destroy(pg->frame_gb);
	pg->frame_gb = fy_generic_builder_create(&gbcfg);
	fyai_error_check(ctx, pg->frame_gb, err_out,
			 "cannot make a builder for the page state");
	pg->last_state = fyai_page_state_generic(pg->frame_gb, st);
	rc = page_doc_walk(ctx, pg->doc, pg->last_state, st->actions,
		st->nactions, &pg->source, st->keys, false, st->review, NULL, 0, pg);
	fyai_error_check(ctx, !rc, err_out, "cannot build the page source");
	page_panels_prune(pg, false);
	rc = page_renderer(pg, cols > 0 ? cols : 80);
	fyai_error_check(ctx, !rc, err_out, "cannot prepare the page renderer");
	rc = fymd_renderer_set_height(pg->renderer, rows > 0 ? rows : 0);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot give the page a height of %d rows", rows);
	rc = fymd_render_with_margins(pg->renderer, pg->source.data,
				      pg->source.len, page_no_margin, NULL,
				      &out, &len);
	fyai_error_check(ctx, !rc, err_out, "cannot render the page");
	rc = fymd_renderer_get_regions(pg->renderer, &fr, &count);
	fyai_error_check(ctx, !rc, err_out, "cannot read the page regions");
	/* The page is drawn as cells onto the canvas; the other slots stand
	 * on it, so the canvas is the first region. */
	nrows = page_count_rows(out, len);
	rc = page_canvas(pg, ft, st, fr, count, out, len, nrows,
			 cols > 0 ? cols : 80);
	fyai_error_check(ctx, !rc, err_out, "cannot build the page canvas");
	if (nrows > 0) {
		regions[n].id = "canvas";
		regions[n].kind = FYTIM_PAGE_SLOT;
		regions[n].row = 0;
		regions[n].col = 0;
		regions[n].width = cols > 0 ? cols : 80;
		regions[n].height = nrows;
		n++;
	}
	pg->blank.len = 0;
	for (r = 0; r < nrows; r++) {
		rc = fyai_buf_append(&pg->blank, "\n");
		fyai_error_check(ctx, !rc, err_out,
				 "cannot build the rows of the page");
	}
	for (i = 0; i < count && n < FYTIM_PAGE_REGIONS_MAX; i++) {
		/* A mark names an area of a review; it has no cells. */
		if (fr[i].kind == FYMD_REGION_MARK)
			continue;
		if (fr[i].kind != FYMD_REGION_ACT &&
		    (!strncmp(fr[i].id, "tile:", 5) ||
		     !strncmp(fr[i].id, "screen:", 7) ||
		     !strncmp(fr[i].id, "text:", 5)))
			tiles++;
		regions[n].id = fr[i].id;
		/* The transcript view and the popup are text the user
		 * selects. */
		regions[n].kind = fr[i].kind == FYMD_REGION_ACT ?
				  FYTIM_PAGE_ACT :
				  !strcmp(fr[i].id, "transcript") ||
				  !strcmp(fr[i].id, "popup") ?
				  FYTIM_PAGE_TEXT : FYTIM_PAGE_SLOT;
		regions[n].row = (int)fr[i].row;
		regions[n].col = fr[i].col;
		regions[n].width = fr[i].width;
		regions[n].height = fr[i].height;
		n++;
	}
	/* Register the header panel button. */
	for (i = 0; i < count; i++) {
		int y, height = (int)fr[i].height;
		const char *action;

		if (fr[i].kind != FYMD_REGION_SLOT || strncmp(fr[i].id, "panel:", 6))
			continue;
		for (y = 0; y < height && n < FYTIM_PAGE_REGIONS_MAX; y++) {
			action = height >= 3 && y == 0 ? "up" :
				height >= 3 && y == height - 1 ? "down" :
				y < height / 2 ? "page-up" : "page-down";
			snprintf(pg->act_ids[n], sizeof(pg->act_ids[n]),
				 "panel.scroll:%s/%s", fr[i].id + 6, action);
			regions[n].id = pg->act_ids[n];
			regions[n].kind = FYTIM_PAGE_ACT;
			regions[n].row = (int)fr[i].row + y;
			regions[n].col = fr[i].col + fr[i].width - 1;
			regions[n].width = regions[n].height = 1;
			n++;
		}
	}
	for (i = 0; i < count && st->header_acts && st->header_right_cols > 0 &&
	     n < FYTIM_PAGE_REGIONS_MAX; i++) {
		if (fr[i].kind == FYMD_REGION_ACT || strcmp(fr[i].id, "header") ||
		    st->header_right_cols >= fr[i].width)
			continue;
		for (j = 0; j < st->header_nacts &&
		     n < FYTIM_PAGE_REGIONS_MAX; j++) {
			regions[n].id = st->header_acts[j].id;
			regions[n].kind = FYTIM_PAGE_ACT;
			regions[n].row = (int)fr[i].row + (int)fr[i].height - 1;
			regions[n].col = fr[i].col + fr[i].width -
					 st->header_right_cols +
					 st->header_acts[j].col;
			regions[n].width = st->header_acts[j].width;
			regions[n].height = 1;
			n++;
		}
	}
	/* A click anywhere on the header row of a view scrolled back returns
	 * it to the end; the acts of the header above stand first. */
	for (i = 0; i < count && st->transcript_scrolled &&
	     n < FYTIM_PAGE_REGIONS_MAX; i++) {
		if (fr[i].kind == FYMD_REGION_ACT || strcmp(fr[i].id, "header"))
			continue;
		regions[n].id = "transcript.bottom";
		regions[n].kind = FYTIM_PAGE_ACT;
		regions[n].row = (int)fr[i].row + (int)fr[i].height - 1;
		regions[n].col = fr[i].col;
		regions[n].width = fr[i].width;
		regions[n].height = 1;
		n++;
	}
	/* The acts of the heads are the page's. */
	for (i = 0; i < count; i++) {
		t = fr[i].kind == FYMD_REGION_ACT ? NULL :
		    page_tile_of(st, fr[i].id, "head");
		if (t && t->rows) {
			rc = page_head_acts(pg, t, &fr[i], regions, &n);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot build the actions of tile %u", t->slot);
		}
		t = fr[i].kind == FYMD_REGION_ACT ? NULL :
		    page_tile_of(st, fr[i].id, "screen");
		if (!t && fr[i].kind != FYMD_REGION_ACT) {
			t = page_tile_of(st, fr[i].id, "text");
			if (t && !t->band)
				t = NULL;
		}
		if (t && (t->surface || t->overflow)) {
			rc = page_bar_acts(pg, t, &fr[i], regions, &n);
			fyai_error_check(ctx, !rc, err_out,
					 "cannot build the scroll bar of tile %u",
					 t->slot);
		}
	}
	pg->last_nregions = n;
	for (i = 0; i < n; i++) {
		rc = snprintf(pg->last_regions[i].id,
			      sizeof(pg->last_regions[i].id), "%s", regions[i].id);
		fyai_error_check(ctx, rc >= 0 &&
				 (size_t)rc < sizeof(pg->last_regions[i].id), err_out,
				 "cannot keep page region %zu", i);
		pg->last_regions[i].act = regions[i].kind == FYTIM_PAGE_ACT;
		pg->last_regions[i].row = regions[i].row;
		pg->last_regions[i].col = regions[i].col;
		pg->last_regions[i].width = regions[i].width;
		pg->last_regions[i].height = regions[i].height;
	}
	res = fytim_page_set(ft, pg->blank.data ? pg->blank.data : "",
			     pg->blank.len, regions, n);
	fymd_free(out);
	out = NULL;
	fyai_error_check(ctx, res == FYTIM_OK, err_out,
			 "the terminal library rejected the page: %s",
			 fytim_result_string(res));
	fyai_diag_tracef(fyai_ctx_diag(fyai_page_ctx(pg)),
			 "page", "cols=%d height=%d rows=%d regions=%zu "
			 "tiles=%zu source=%zu transcript=%d pane=%d prompt=%d",
			 cols, rows, fytim_page_rows(ft), n, tiles,
			 pg->source.len, st->transcript_rows, st->pane_rows,
			 st->prompt_rows);
	return 0;

err_out:
	fymd_free(out);
	return -1;
}

/* Append @text and, when it does not end one, a newline. */
static int page_report_block(struct fyai_buf *md, const char *text)
{
	size_t len = text ? strlen(text) : 0;

	return (len && fyai_buf_append(md, text)) ||
	       ((!len || text[len - 1] != '\n') &&
		fyai_buf_append(md, "\n"));
}

int fyai_page_report(const struct fyai_page *pg, struct fyai_buf *md)
{
	char line[FYTIM_PAGE_ID_MAX + 96];
	fy_generic yaml;
	size_t i;

	if (!pg || !md)
		return -1;
	if (fyai_buf_append(md, "## The page\n\n"))
		return -1;
	if (pg->doc_path && !pg->rejected) {
		if (fyai_buf_append(md, "The document is the file of "
					   "`display/page`:\n\n```text\n") ||
		    page_report_block(md, pg->doc_path) ||
		    fyai_buf_append(md, "```\n\n"))
			return -1;
	} else if (fyai_buf_append(md, "The document is the embedded "
					  "`data/page.yaml`.\n\n")) {
		return -1;
	}
	if (pg->rejected &&
	    (fyai_buf_append(md, "The file of `display/page` is not "
				    "used:\n\n```text\n") ||
	     page_report_block(md, pg->rejected) ||
	     fyai_buf_append(md, "```\n\n")))
		return -1;
	if (fyai_buf_append(md, "### State\n\n"))
		return -1;
	if (pg->frame_gb && fy_is_mapping(pg->last_state)) {
		yaml = fy_gb_emit(pg->frame_gb, pg->last_state,
				  FYAI_YAML_EMIT_FLAGS, NULL);
		if (fyai_buf_append(md, "```yaml\n") ||
		    page_report_block(md, fy_castp(&yaml, "")) ||
		    fyai_buf_append(md, "```\n\n"))
			return -1;
	} else if (fyai_buf_append(md, "No frame is drawn yet.\n\n")) {
		return -1;
	}
	if (fyai_buf_append(md, "### Source\n\n````text\n") ||
	    page_report_block(md, pg->source.data) ||
	    fyai_buf_append(md, "````\n\n### Regions\n\n```text\n"))
		return -1;
	for (i = 0; i < pg->last_nregions; i++) {
		snprintf(line, sizeof(line), "%-24s %-4s row %d col %d %dx%d\n",
			 pg->last_regions[i].id,
			 pg->last_regions[i].act ? "act" : "slot",
			 pg->last_regions[i].row, pg->last_regions[i].col,
			 pg->last_regions[i].width, pg->last_regions[i].height);
		if (fyai_buf_append(md, line))
			return -1;
	}
	return fyai_buf_append(md, "```\n");
}

/* The name of the area that @r shows in a review, or NULL. */
static const char *page_review_area(const struct fymd_region *r)
{
	size_t plen = strlen(PAGE_REVIEW_MARK);

	if (r->kind == FYMD_REGION_MARK)
		return !strncmp(r->id, PAGE_REVIEW_MARK, plen) ?
		       r->id + plen : NULL;
	return r->kind == FYMD_REGION_SLOT ? r->id : NULL;
}

int fyai_page_review_paint(const struct fyai_cfg *cfg,
			   struct fytim_cell *cells, int nrows, int cols,
			   const struct fymd_region *fr, size_t count)
{
	struct fytim_cell sample, *cell;
	char role[32], fallback[16], sgr[96], label[FYTIM_PAGE_ID_MAX + 3];
	const char *name, *on;
	int k = 0, r, c, row, col, w, h, n;
	uint32_t colour;
	size_t i;

	if (!cells || nrows < 1 || cols < 1)
		return 0;
	for (i = 0; i < count; i++) {
		name = page_review_area(&fr[i]);
		if (!name)
			continue;
		row = (int)fr[i].row;
		/* A row is named from its first column to the edge. */
		col = fr[i].kind == FYMD_REGION_MARK ? 0 : fr[i].col;
		w = fr[i].kind == FYMD_REGION_MARK ? cols : fr[i].width;
		h = fr[i].height;
		if (row >= nrows || col >= cols || w < 1 || h < 1)
			continue;
		/* The colour of the area is the next of the palette series,
		 * else of the ANSI colours. */
		snprintf(role, sizeof(role), "mermaid.series.%d", k % 8);
		snprintf(fallback, sizeof(fallback), "\x1b[3%dm", 1 + k % 6);
		on = markdown_role_on(cfg, role, fallback);
		n = snprintf(sgr, sizeof(sgr), "%s ", on);
		memset(&sample, 0, sizeof(sample));
		sample.fg = sample.bg = FYTIM_COLOR_DEFAULT;
		sample.width = 1;
		if (n <= 0 || (size_t)n >= sizeof(sgr) ||
		    fytim_cells_draw_text(&sample, 1, 1, 0, 0, 1, 1, sgr,
					  (size_t)n) < 0)
			return -1;
		colour = sample.fg != FYTIM_COLOR_DEFAULT ? sample.fg :
			 FYTIM_COLOR_INDEXED | (uint32_t)(1 + k % 6);
		k++;
		for (r = row; r < row + h && r < nrows; r++)
			for (c = col; c < col + w && c < cols; c++)
				cells[(size_t)r * cols + c].bg = colour;
		/* The name stands reversed on the colour at the top right of
		 * the area: text and a program start at the left. */
		n = snprintf(label, sizeof(label), " %s ", name);
		if (n > w)
			n = w;
		col = col + w - n;
		for (c = 0; c < n && col + c < cols; c++) {
			cell = &cells[(size_t)row * cols + col + c];
			memset(cell->chars, 0, sizeof(cell->chars));
			cell->chars[0] = (unsigned char)label[c];
			cell->width = 1;
			cell->fg = colour;
			cell->bg = FYTIM_COLOR_DEFAULT;
			cell->attrs = FYTIM_ATTR_BOLD | FYTIM_ATTR_REVERSE;
			cell->link = 0;
		}
	}
	return 0;
}

/* The SGR parameters of @colour as a foreground (@base 30) or a background
 * (@base 40). */
static int page_colour_sgr(struct fyai_buf *out, uint32_t colour,
			   int base)
{
	char buf[32];
	uint32_t n;

	if (colour == FYTIM_COLOR_DEFAULT || colour == FYTIM_COLOR_REVERSED)
		return 0;
	if (colour & FYTIM_COLOR_INDEXED) {
		n = colour & 0xff;
		if (n < 8)
			snprintf(buf, sizeof(buf), ";%u", base + n);
		else if (n < 16)
			snprintf(buf, sizeof(buf), ";%u", base + 60 + n - 8);
		else
			snprintf(buf, sizeof(buf), ";%d;5;%u", base + 8, n);
	} else {
		snprintf(buf, sizeof(buf), ";%d;2;%u;%u;%u", base + 8,
			 (colour >> 16) & 0xff, (colour >> 8) & 0xff,
			 colour & 0xff);
	}
	return fyai_buf_append(out, buf);
}

/* @cells as rows of text, with SGR when @colour is set. */
static int page_cells_sgr(const struct fytim_cell *cells, int nrows,
			  int cols, bool colour, struct fyai_buf *out)
{
	static const struct {
		uint32_t attr;
		const char *sgr;
	} attrs[] = {
		{ FYTIM_ATTR_BOLD, ";1" }, { FYTIM_ATTR_DIM, ";2" },
		{ FYTIM_ATTR_ITALIC, ";3" }, { FYTIM_ATTR_UNDERLINE, ";4" },
		{ FYTIM_ATTR_REVERSE, ";7" }, { FYTIM_ATTR_STRIKE, ";9" },
	};
	const struct fytim_cell *cell, *prev;
	char utf8[8];
	uint32_t cp;
	size_t a, j;
	int r, c, rc;

	for (r = 0; r < nrows; r++) {
		prev = NULL;
		for (c = 0; c < cols; c++) {
			cell = &cells[(size_t)r * cols + c];
			/* The cell after a wide glyph is its right half. */
			if (c > 0 && cell[-1].width == 2 && !cell->chars[0])
				continue;
			if (colour && (!prev || prev->fg != cell->fg ||
				       prev->bg != cell->bg ||
				       prev->attrs != cell->attrs)) {
				rc = fyai_buf_append(out, "\x1b[0");
				for (a = 0; !rc && a < sizeof(attrs) /
					    sizeof(attrs[0]); a++)
					if (cell->attrs & attrs[a].attr)
						rc = fyai_buf_append(
							out, attrs[a].sgr);
				rc = rc || page_colour_sgr(out, cell->fg, 30) ||
				     page_colour_sgr(out, cell->bg, 40) ||
				     fyai_buf_append(out, "m");
				if (rc)
					return -1;
			}
			prev = cell;
			if (!cell->chars[0] &&
			    fyai_buf_append(out, " "))
				return -1;
			for (j = 0; j < FYTIM_CELL_CHARS && cell->chars[j];
			     j++) {
				cp = cell->chars[j];
				if (cp < 0x80) {
					utf8[0] = (char)cp;
					utf8[1] = '\0';
				} else if (cp < 0x800) {
					utf8[0] = (char)(0xc0 | (cp >> 6));
					utf8[1] = (char)(0x80 | (cp & 0x3f));
					utf8[2] = '\0';
				} else if (cp < 0x10000) {
					utf8[0] = (char)(0xe0 | (cp >> 12));
					utf8[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
					utf8[2] = (char)(0x80 | (cp & 0x3f));
					utf8[3] = '\0';
				} else {
					utf8[0] = (char)(0xf0 | (cp >> 18));
					utf8[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
					utf8[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
					utf8[3] = (char)(0x80 | (cp & 0x3f));
					utf8[4] = '\0';
				}
				if (fyai_buf_append(out, utf8))
					return -1;
			}
		}
		if (fyai_buf_append(out, colour ? "\x1b[0m\n" : "\n"))
			return -1;
	}
	return 0;
}

int fyai_page_review(struct fyai_page *pg, fy_generic state, int cols,
		     int rows, struct fy_generic_builder *gb,
		     struct fyai_buf *picture, fy_generic *areas)
{
	struct fyai_ctx *ctx;
	struct fyai_buf source = {0};
	struct fytim_cell *cells = NULL;
	const struct fymd_region *fr;
	const char *name;
	size_t len = 0, count = 0, i, need;
	char *out = NULL;
	int rc, nrows;

	if (!pg || !gb || !picture || !areas || cols < 1 || rows < 1)
		return -1;
	ctx = fyai_page_ctx(pg);
	*areas = fy_seq_empty;
	rc = fyai_page_transcribe(ctx, pg->doc, state, pg->actions,
				  pg->nactions, &source, NULL, true);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot build the page source for the review");
	rc = page_renderer(pg, cols);
	fyai_error_check(ctx, !rc, err_out, "cannot prepare the page renderer");
	rc = fymd_renderer_set_height(pg->renderer, rows);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot give the page a height of %d rows", rows);
	rc = fymd_render_with_margins(pg->renderer, source.data, source.len,
				      page_no_margin, NULL, &out, &len);
	fyai_error_check(ctx, !rc, err_out, "cannot render the page");
	rc = fymd_renderer_get_regions(pg->renderer, &fr, &count);
	fyai_error_check(ctx, !rc, err_out, "cannot read the page regions");
	nrows = page_count_rows(out, len);
	need = (size_t)(nrows > 0 ? nrows : 1) * (size_t)cols;
	cells = calloc(need, sizeof(*cells));
	fyai_error_check(ctx, cells, err_out,
			 "cannot allocate the cells of the page review");
	for (i = 0; i < need; i++) {
		cells[i].fg = cells[i].bg = FYTIM_COLOR_DEFAULT;
		cells[i].width = 1;
	}
	rc = nrows > 0 ? fytim_cells_draw_text(cells, nrows, cols, 0, 0, cols,
					       nrows, out, len) : 0;
	fyai_error_check(ctx, rc >= 0, err_out,
			 "cannot draw the page rows into cells");
	rc = fyai_page_review_paint(ctx->cfg, cells, nrows, cols, fr, count);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot paint the areas of the page review");
	rc = page_cells_sgr(cells, nrows, cols,
			    markdown_color_enabled(ctx->cfg->color), picture);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot write the picture of the page review");
	for (i = 0; i < count; i++) {
		name = page_review_area(&fr[i]);
		if (!name)
			continue;
		*areas = fy_append(gb, *areas, fy_mapping(gb,
			"area", fy_value(gb, name),
			"kind", fr[i].kind == FYMD_REGION_MARK ? "row" : "slot",
			"row", (long long)fr[i].row,
			"col", fr[i].kind == FYMD_REGION_MARK ? 0 : fr[i].col,
			"width", fr[i].kind == FYMD_REGION_MARK ? cols :
				 fr[i].width,
			"height", fr[i].height));
	}
	free(cells);
	fymd_free(out);
	free(source.data);
	return 0;

err_out:
	free(cells);
	fymd_free(out);
	free(source.data);
	return -1;
}
