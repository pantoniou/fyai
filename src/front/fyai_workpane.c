/*
 * fyai_workpane.c - the one owner of work-pane geometry, focus, and zoom
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include <libfytimui.h>

#include "fyai.h"
#include "fyai_chrome.h"
#include "fyai_diag.h"
#include "fyai_trace.h"
#include "fyai_sink.h"
#include "fyai_terminal.h"
#include "fyai_ui.h"
#include "fyai_workpane.h"
#include "fyai_page.h"
#include "fyai_markdown.h"

struct fyai_workpane_tile {
	struct fytim_surface *surface;
	struct fytim_workband *band;
	enum fyai_workpane_tile_kind kind;

	void *owner;
	const struct fyai_workpane_tile_ops *ops;

	/* Layout request. */
	int preferred_rows;
	int max_rows;

	/* Layout grant. */
	int granted_rows;
	int granted_cols;

	/* Program grid. */
	int grid_rows;
	int grid_cols;

	bool selectable;
	bool minimized;			/* show only the header below screens */
	/* The last page had no room for the tile: it is outside the grid. */
	bool overflow;
	/* What the panel line of an overflowed tile says: its title (UI
	 * Markdown, first line) and its state. */
	char *title;
	enum fyai_ui_mark mark;
	bool agent;		/* listed with the agents, any kind */

	/* The clickable regions of the head. */
	struct markdown_region *regions;
	size_t nregions;

	/* Presentation thresholds. */
	struct fyai_workpane_ladder ladder;
	enum fyai_workpane_present present;

	int head_cols;			/* width used to render the header */

	/* The page slot "tile:N" the tile stands in. */
	unsigned int slot;

	/* The rendered head a page draws, and its rows. */
	char *head;
	int head_rows;

	/* A tile of text scrolled back stays on the same rows while the
	 * content grows: it keeps the first row it shows, not the distance
	 * from the end. */
	bool scrolled;
	int scroll_top;

	/* What the last page gave the screen, which it draws itself. */
	int page_rows, page_cols;
	bool page_granted;

	struct fyai_workpane_tile *next;
};

struct fyai_workpane_manager {
	struct fyai_ctx *ctx;
	struct fytim *ft;
	struct fytim_workpane *pane;
	int refs;			/* tiles holding the pane open */

	enum fyai_workpane_mode mode;
	enum fyai_workpane_disposition disposition;

	int fixed_rows;			/* rows when the disposition is FIXED */
	int max_rows;			/* configured pane ceiling, 0 for none */
	int terminal_rows;
	int terminal_cols;
	int resolved_max_rows;		/* what the pane was last capped at */
	int room;			/* rows the page gives the pane, or 0 */

	struct fytim_surface *focused;
	struct fytim_surface *zoomed;
	bool hidden;			/* pane is not rendered */

	fyai_ui_keys_fn keys_cb;
	void *keys_user;

	enum fyai_workpane_layout layout;
	enum fyai_workpane_pos position;
	int columns;			/* tracks for LAYOUT_COLUMNS */
	fyai_workpane_policy_fn policy;
	void *policy_user;

	bool layout_pending;
	bool reconciling;

	char *cap_text;			/* the cap row the pane shows, or NULL */

	unsigned int next_slot;		/* the slot the next tile takes */

	struct fyai_workpane_tile *tiles;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_workpane_manager_ctx(const struct fyai_workpane_manager *o)
{
	return o->ctx;
}

/* Keep the fitted-track marker compatible with the layout library. */
_Static_assert(FYAI_WORKPANE_TRACK_FIT == FYTIM_TRACK_FIT,
	       "the fitted-track marker must match the layout library");

#define for_each_tile(_t, _wm) \
	for ((_t) = (_wm)->tiles; (_t); (_t) = (_t)->next)

static int workpane_tile_infos(const struct fyai_workpane_manager *wm,
			       struct fyai_workpane_tile_info *info,
			       struct fyai_workpane_tile **order);

static struct fyai_workpane_tile *
workpane_tile(const struct fyai_workpane_manager *wm,
	      const struct fytim_surface *sf)
{
	struct fyai_workpane_tile *t;

	if (!wm || !sf)
		return NULL;
	for_each_tile(t, wm)
		if (t->surface == sf)
			return t;
	return NULL;
}

static int workpane_cap_rows(const struct fyai_workpane_manager *wm,
			     int rows);

/* Resolve pane disposition for the current terminal height. */
static int fyai_workpane_resolve_rows(const struct fyai_workpane_manager *wm)
{
	const struct fyai_workpane_tile *t;

	/* Choosing the session is the only work yet: no cap applies. */
	t = workpane_tile(wm, wm->zoomed);
	if (t && t->kind == FYAI_WORKPANE_TILE_PICKER)
		return 0;
	return workpane_cap_rows(wm, wm->terminal_rows > 0 ?
				 wm->terminal_rows : 1);
}

int fyai_workpane_ceiling(const struct fyai_workpane_manager *wm, int rows)
{
	int cap;

	if (!wm)
		return rows;
	cap = workpane_cap_rows(wm, rows > 0 ? rows : 1);
	return cap > 0 ? cap : rows;
}

/* The cap of the disposition and the ceiling for a terminal of @rows. */
static int workpane_cap_rows(const struct fyai_workpane_manager *wm,
			     int rows)
{
	int cap = 0;

	switch (wm->disposition) {
	case FYAI_WORKPANE_FIXED:
		cap = wm->fixed_rows > 0 ? wm->fixed_rows : rows;
		break;
	case FYAI_WORKPANE_HALF:
		cap = (rows + 1) / 2;
		break;
	case FYAI_WORKPANE_QUARTER:
		cap = (rows + 3) / 4;
		break;
	case FYAI_WORKPANE_FULL:
		cap = 0;
		break;
	}
	/* Apply the configured pane ceiling. */
	if (wm->max_rows > 0 && (cap <= 0 || wm->max_rows < cap))
		cap = wm->max_rows;
	return cap;
}

static const char *workpane_disposition_name(enum fyai_workpane_disposition d)
{
	switch (d) {
	case FYAI_WORKPANE_HALF:	return "half";
	case FYAI_WORKPANE_QUARTER:	return "quarter";
	case FYAI_WORKPANE_FIXED:	return "fixed";
	case FYAI_WORKPANE_FULL:	break;
	}
	return "full";
}

/*
 * Read the current terminal size. The library stores the size from its last
 * pump. This value is one frame old during a resize. A tile request that uses
 * it asks for the rows of the old window, and the grant then gives the old
 * height with the new width. Use the terminal size for the frame that follows.
 */

static void workpane_tile_free(struct fyai_workpane_tile *t)
{
	markdown_regions_free(t->regions, t->nregions);
	free(t->head);
	free(t->title);
	free(t);
}

static void workpane_sample_size(struct fyai_workpane_manager *wm)
{
	int cols = 0, rows = 0;
	bool sampled = false;
	int fd;

	fd = fyai_ui_tty_fd(fyai_workpane_manager_ctx(wm));
	if (fd >= 0)
		sampled = terminal_window_size(fd, &rows, &cols);
	if (!sampled && wm->ft)
		(void)fytim_size(wm->ft, &cols, &rows);
	if (rows > 0)
		wm->terminal_rows = rows;
	if (cols > 0)
		wm->terminal_cols = cols;
}

void fyai_workpane_adopt_config(struct fyai_workpane_manager *wm)
{
	const struct fyai_cfg *cfg;
	const char *policy;

	if (!wm)
		return;
	cfg = fyai_workpane_manager_ctx(wm)->cfg;
	wm->max_rows = cfg->work_max_rows;
	wm->columns = cfg->work_columns;
	wm->layout = FYAI_WORKPANE_LAYOUT_AUTO;
	if (cfg->work_layout) {
		if (!strcmp(cfg->work_layout, "stack"))
			wm->layout = FYAI_WORKPANE_LAYOUT_STACK;
		else if (!strcmp(cfg->work_layout, "columns"))
			wm->layout = FYAI_WORKPANE_LAYOUT_COLUMNS;
		else if (!strcmp(cfg->work_layout, "main-top"))
			wm->layout = FYAI_WORKPANE_LAYOUT_MAIN_TOP;
		else if (!strcmp(cfg->work_layout, "main-left"))
			wm->layout = FYAI_WORKPANE_LAYOUT_MAIN_LEFT;
	}
	wm->position = FYAI_WORKPANE_POS_ABOVE;
	if (cfg->work_position && !strcmp(cfg->work_position, "below-prompt"))
		wm->position = FYAI_WORKPANE_POS_BELOW;
	wm->fixed_rows = 0;
	policy = cfg->work_zoom_rows;
	if (cfg->work_zoom_fixed_rows > 0) {
		wm->disposition = FYAI_WORKPANE_FIXED;
		wm->fixed_rows = cfg->work_zoom_fixed_rows;
	} else if (policy && !strcmp(policy, "half")) {
		wm->disposition = FYAI_WORKPANE_HALF;
	} else if (policy && !strcmp(policy, "quarter")) {
		wm->disposition = FYAI_WORKPANE_QUARTER;
	} else {
		wm->disposition = FYAI_WORKPANE_FULL;
	}
	wm->layout_pending = true;
}

struct fyai_workpane_manager *fyai_workpane_create(struct fyai_ctx *ctx,
						   struct fytim *ft)
{
	struct fyai_workpane_manager *wm;

	if (!ctx || !ctx->cfg)
		return NULL;
	wm = calloc(1, sizeof(*wm));
	if (!wm)
		return NULL;
	wm->ctx = ctx;
	wm->ft = ft;
	wm->mode = FYAI_WORKPANE_NORMAL;
	workpane_sample_size(wm);
	fyai_workpane_adopt_config(wm);
	return wm;
}

void fyai_workpane_destroy(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t, *n;

	if (!wm)
		return;
	for (t = wm->tiles; t; t = n) {
		n = t->next;
		workpane_tile_free(t);
	}
	if (wm->pane)
		fytim_workpane_destroy(wm->pane);
	free(wm->cap_text);
	free(wm);
}

static unsigned int workpane_controls(const struct fyai_ctx *ctx)
{
	/* fyai handles header buttons; the library handles the scroll bar. */
	if (fyai_chrome_level(ctx) != FYAI_CHROME_FULL)
		return 0;
	return FYTIM_WORKPANE_SCROLLBAR | FYTIM_WORKPANE_ARROWS;
}

bool fyai_workpane_wants_mouse(const struct fyai_ctx *ctx)
{
	return fyai_chrome_level(ctx) != FYAI_CHROME_NONE;
}

int fyai_workpane_cap_source(const struct fyai_workpane_manager *wm,
			     char *buf, size_t size)
{
	const struct fyai_workpane_tile *t;
	struct fyai_chrome_cap cap = { 0 };
	char height[24];

	if (!wm)
		return snprintf(buf, size, "%s", "");
	for_each_tile(t, wm) {
		cap.tiles++;
		/* A tile that overflowed has its line in a panel. */
		if (t->present == FYAI_WORKPANE_PRESENT_HIDDEN && !t->overflow)
			cap.hidden++;
	}
	if (wm->disposition == FYAI_WORKPANE_FIXED)
		snprintf(height, sizeof(height), "%d rows", wm->fixed_rows);
	else
		snprintf(height, sizeof(height), "%s",
			 workpane_disposition_name(wm->disposition));
	cap.height = height;
	cap.zoomed = wm->zoomed != NULL;
	return fyai_chrome_cap_source(fyai_workpane_manager_ctx(wm), &cap, buf, size);
}

/*
 * Draw the cap row when the configuration asks for one. The row is drawn at
 * the width of the terminal; the render reserves a right margin, so it is
 * made that much wider. Setting the same text again changes nothing.
 */
static void workpane_cap_update(struct fyai_workpane_manager *wm)
{
	struct fyai_buf out = {0};
	struct fyai_cfg *cfg;
	char source[512];
	char *top;
	int saved_width;
	int n;

	if (!wm || !wm->pane)
		return;
	cfg = fyai_workpane_manager_ctx(wm)->cfg;
	if (!cfg->work_cap)
		return;
	n = fyai_workpane_cap_source(wm, source, sizeof(source));
	if (n <= 0 || (size_t)n >= sizeof(source))
		return;
	saved_width = cfg->render_width;
	if (wm->terminal_cols > 0)
		cfg->render_width = wm->terminal_cols + markdown_gutter_cols(cfg);
	if (markdown_render_margins_ui(cfg, source, (size_t)n, &out, "", "",
				       NULL, NULL)) {
		cfg->render_width = saved_width;
		free(out.data);
		return;
	}
	cfg->render_width = saved_width;
	fyai_buf_trim(&out);
	if (!out.data || asprintf(&top, "\n%s", out.data) < 0) {
		free(out.data);
		return;
	}
	free(out.data);
	if (wm->cap_text && !strcmp(wm->cap_text, top)) {
		free(top);
		return;
	}
	free(wm->cap_text);
	wm->cap_text = top;
	(void)fytim_workpane_set_top(wm->pane, wm->cap_text);
}

void fyai_workpane_configure(struct fyai_workpane_manager *wm)
{
	const struct fyai_cfg *cfg;
	const char *frame;
	int cols = 0;

	if (!wm || !wm->pane)
		return;
	cfg = fyai_workpane_manager_ctx(wm)->cfg;
	/* The arrangement decides the columns; the automatic one still needs
	 * the count a host asked for. */
	if (wm->layout == FYAI_WORKPANE_LAYOUT_COLUMNS)
		cols = wm->columns;
	else if (wm->layout == FYAI_WORKPANE_LAYOUT_STACK)
		cols = 1;
	(void)fytim_workpane_set_place(wm->pane,
			wm->position == FYAI_WORKPANE_POS_BELOW ?
			FYTIM_WORKPANE_BELOW_PROMPT :
			FYTIM_WORKPANE_ABOVE_PROMPT);
	(void)fytim_workpane_set_columns(wm->pane, cols);
	(void)fytim_workpane_set_min_tile_cols(wm->pane, cfg->work_min_tile_cols);
	/* The cap row takes the place of the frame above the pane. */
	free(wm->cap_text);
	wm->cap_text = NULL;
	if (cfg->work_cap)
		workpane_cap_update(wm);
	else {
		/* One blank row separates the pane from the transcript. */
		frame = fyai_chrome_text(cfg->work_frame);
		if (asprintf(&wm->cap_text, "%s%s", frame ? "\n" : " ",
			     frame ? : "") < 0)
			wm->cap_text = NULL;
		(void)fytim_workpane_set_top(wm->pane, wm->cap_text);
	}
	(void)fytim_workpane_set_bottom(wm->pane,
					fyai_chrome_text(cfg->work_frame));
	(void)fytim_workpane_set_tile_sep(wm->pane, cfg->tile_sep);
	(void)fytim_workpane_set_controls(wm->pane, workpane_controls(fyai_workpane_manager_ctx(wm)));
	wm->layout_pending = true;
}

struct fytim_workpane *fyai_workpane_acquire(struct fyai_workpane_manager *wm)
{
	if (!wm || !wm->ft)
		return NULL;
	if (!wm->pane) {
		wm->pane = fytim_workpane_create(wm->ft);
		if (!wm->pane)
			return NULL;
		wm->refs = 0;
		wm->resolved_max_rows = -1;
	}
	fyai_workpane_configure(wm);
	wm->refs++;
	return wm->pane;
}

int fyai_workpane_tile_set_head(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, const char *rows)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);
	char *copy = NULL;
	const char *p;
	int n = 0;

	if (!t)
		return -1;
	if (!fy_str_empty(rows)) {
		copy = strdup(rows);
		fyai_error_check(fyai_workpane_manager_ctx(wm), copy, err_out,
				 "cannot keep the head of a tile");
		for (n = 1, p = rows; *p; p++)
			n += *p == '\n';
	}
	free(t->head);
	t->head = copy;
	t->head_rows = n;
	return 0;

err_out:
	return -1;
}

int fyai_workpane_page_tiles(const struct fyai_workpane_manager *wm,
			     struct fyai_page_tile *tiles, int max)
{
	const struct fyai_workpane_tile *t;
	struct fyai_page_tile *pt;
	int n = 0, req, rows = 0, cols = 0;

	if (!wm || !tiles)
		return 0;
	for_each_tile(t, wm) {
		if (n >= max)
			break;
		if (!t->surface && !t->band)
			continue;
		pt = &tiles[n++];
		memset(pt, 0, sizeof(*pt));
		pt->ctx = fyai_workpane_manager_ctx(wm);
		pt->slot = t->slot;
		pt->surface = t->surface;
		pt->band = t->surface ? NULL : t->band;
		pt->rows = t->head;
		pt->acts = t->regions;
		pt->nacts = t->nregions;
		pt->present = (int)t->present;
		pt->scrolled = t->scrolled;
		pt->scroll_top = t->scroll_top;
		pt->items = fyai_chrome_items(fyai_workpane_manager_ctx(wm), t->kind,
					      FYAI_CHROME_RUNNING);
		fyai_ui_surface_chrome(t->surface, &pt->margin, &pt->margin_cols,
				       &pt->ground, &pt->mix);
		/* The rows the screen asks for, as the reconcile asks layout. */
		req = t->preferred_rows;
		if (req < 0)
			req = wm->terminal_rows > 0 ? wm->terminal_rows : 0;
		if (req <= 0 && t->surface &&
		    fytim_surface_size(t->surface, &rows, &cols) == FYTIM_OK)
			req = rows;
		if (req < 1)
			req = 1;
		if (t->max_rows > 0 && req > t->max_rows)
			req = t->max_rows;
		pt->content_rows = req;
	}
	return n;
}

void fyai_workpane_tile_set_page_grant(struct fyai_workpane_manager *wm,
				       const struct fytim_surface *sf,
				       int rows, int cols)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t)
		return;
	t->page_rows = rows;
	t->page_cols = cols;
	t->page_granted = true;
}

static struct fyai_workpane_tile *
workpane_band_tile(const struct fyai_workpane_manager *wm,
		   const struct fytim_workband *band)
{
	struct fyai_workpane_tile *t;

	if (!wm || !band)
		return NULL;
	for_each_tile(t, wm)
		if (!t->surface && t->band == band)
			return t;
	return NULL;
}

void fyai_workpane_band_set_page_grant(struct fyai_workpane_manager *wm,
				       const struct fytim_workband *band,
				       int rows, int cols)
{
	struct fyai_workpane_tile *t = workpane_band_tile(wm, band);

	if (!t)
		return;
	t->page_rows = rows;
	t->page_cols = cols;
	t->page_granted = true;
}

bool fyai_workpane_band_page_grant(const struct fyai_workpane_manager *wm,
				   const struct fytim_workband *band, int *rows,
				   int *cols)
{
	const struct fyai_workpane_tile *t = workpane_band_tile(wm, band);

	if (!t || !t->page_granted)
		return false;
	*rows = t->page_rows;
	*cols = t->page_cols;
	return true;
}

bool fyai_workpane_tile_page_grant(const struct fyai_workpane_manager *wm,
				   const struct fytim_surface *sf, int *rows,
				   int *cols)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t || !t->page_granted)
		return false;
	*rows = t->page_rows;
	*cols = t->page_cols;
	return true;
}

bool fyai_workpane_band_scroll(struct fyai_workpane_manager *wm,
			       unsigned int slot, int delta, bool pages)
{
	struct fyai_workpane_tile *t;
	int lines = 0, rows, top, max;

	if (!wm)
		return false;
	for_each_tile(t, wm)
		if (!t->surface && t->band && t->slot == slot)
			break;
	if (!t || t->surface || !t->band)
		return false;
	(void)fytim_workband_content(t->band, &lines);
	rows = t->page_granted ? t->page_rows : lines;
	max = fytim_workband_max_rows(t->band);
	if (!t->page_granted && max > 0 && rows > max)
		rows = max;
	if (rows < 1 || lines <= rows)
		return true;
	if (pages)
		delta *= rows;
	/* The tail follows the content, so the first row shown is derived. */
	top = t->scrolled ? t->scroll_top : lines - rows;
	top -= delta;
	if (top > lines - rows)
		top = lines - rows;
	if (top < 0)
		top = 0;
	/* Back at the tail, the tile follows what arrives again. */
	t->scrolled = top < lines - rows;
	t->scroll_top = top;
	return true;
}

void fyai_workpane_bands_follow(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t;

	if (!wm)
		return;
	for_each_tile(t, wm)
		if (!t->surface)
			t->scrolled = false;
}

bool fyai_workpane_surface_slot(const struct fyai_workpane_manager *wm,
				const struct fytim_surface *sf,
				unsigned int *slotp)
{
	const struct fyai_workpane_tile *t;

	if (!wm || !sf)
		return false;
	for_each_tile(t, wm)
		if (t->surface == sf) {
			*slotp = t->slot;
			return true;
		}
	return false;
}

struct fytim_surface *
fyai_workpane_slot_surface(const struct fyai_workpane_manager *wm,
			   unsigned int slot)
{
	const struct fyai_workpane_tile *t;

	if (!wm)
		return NULL;
	for_each_tile(t, wm)
		if (t->slot == slot)
			return t->surface;
	return NULL;
}

/* The fewest rows that the tracks of @g take, @live rows under each head. */
static int workpane_grid_floor(const struct fyai_workpane_grid *g, int live)
{
	int r, rows = 0;

	for (r = 0; r < g->rows; r++) {
		if (g->row_size[r] == FYAI_WORKPANE_TRACK_FIT)
			rows += 1;
		else if (g->row_size[r] > 0 && g->row_size[r] < 1 + live)
			rows += g->row_size[r];
		else
			rows += 1 + live;
	}
	return rows;
}

/*
 * Place the tiles of @info and @order in @g, in @height rows when it is
 * positive. The tiles stay tiles while each can have its head and the live
 * rows of the configuration; else they overflow to one line each in the
 * panels, and only the tile with the focus stays. Returns the tiles placed,
 * which stand first in both arrays.
 */
static int workpane_place_fitting(struct fyai_workpane_manager *wm,
				  struct fyai_workpane_tile_info *info,
				  struct fyai_workpane_tile **order, int n,
				  int height, struct fyai_workpane_grid *g)
{
	const struct fyai_cfg *cfg = fyai_workpane_manager_ctx(wm)->cfg;
	int i, live, kept;

	live = cfg->tile_live_rows > 0 ? cfg->tile_live_rows : 1;
	if (!fyai_workpane_place(wm, info, n, g) &&
	    (height <= 0 || n <= 1 || workpane_grid_floor(g, live) <= height))
		return n;
	if (height > 0 && n > 1) {
		for (i = 0, kept = 0; i < n; i++) {
			if (!info[i].focused) {
				order[i]->overflow = true;
				continue;
			}
			info[kept] = info[i];
			order[kept++] = order[i];
		}
		n = kept;
		if (n < 1)
			return 0;
		if (!fyai_workpane_place(wm, info, n, g))
			return n;
	}
	/* A layout that places nothing stacks the tiles. */
	memset(g, 0, sizeof(*g));
	for (i = FYAI_WORKPANE_GRID_MAX; height > 0 && i < n; i++)
		order[i]->overflow = true;
	if (n > FYAI_WORKPANE_GRID_MAX)
		n = FYAI_WORKPANE_GRID_MAX;
	g->rows = n;
	g->cols = 1;
	for (i = 0; i < n; i++) {
		g->place[i].row = i;
		g->place[i].row_span = g->place[i].col_span = 1;
	}
	return n;
}

int fyai_workpane_page_grid(struct fyai_workpane_manager *wm, int height,
			    const char *sep, int sep_cols,
			    const struct fyai_page_layout *lay,
			    const char *lead,
			    struct fyai_buf *out, int *rowsp)
{
	struct fyai_workpane_tile_info info[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_tile *order[FYAI_WORKPANE_TILES_MAX];
	struct fyai_page_cell cells[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_grid g;
	int n, i, rows = 0, limit, rc;
	bool side;

	if (!wm)
		return -1;
	/* A hidden pane is not on the page. */
	if (wm->hidden)
		return 1;
	n = workpane_tile_infos(wm, info, order);
	if (n < 1)
		return 1;
	/* Each pass decides again which tiles overflow: the sizing pass within
	 * the pane ceiling, the fitted pass within the rows it got. */
	for (i = 0; i < n; i++)
		order[i]->overflow = false;
	limit = height;
	if (limit <= 0) {
		limit = wm->resolved_max_rows > 0 ? wm->resolved_max_rows :
			wm->terminal_rows;
		if (wm->room > 0 && wm->room < limit)
			limit = wm->room;
	}
	memset(&g, 0, sizeof(g));
	if (lay && lay->side) {
		if (wm->zoomed) {
			for (i = 0; i < n && order[i]->surface != wm->zoomed;
			     i++)
				;
			if (i < n)
				order[0] = order[i];
			if (i < n)
				n = 1;
		}
		fyai_page_side_place(lay, n, wm->zoomed && n == 1, &g);
		for (i = g.rows; i < n; i++)
			order[i]->overflow = true;
		if (n > g.rows)
			n = g.rows;
	} else if (wm->zoomed) {
		/* A zoomed tile is the pane. */
		for (i = 0; i < n && order[i]->surface != wm->zoomed; i++)
			;
		if (i == n)
			return 1;
		order[0] = order[i];
		n = 1;
		g.rows = g.cols = 1;
		g.row_size[0] = 0;
	} else {
		n = workpane_place_fitting(wm, info, order, n, limit, &g);
		/* No tile fits: all go to the panels. */
		if (n < 1) {
			if (rowsp)
				*rowsp = 0;
			return 0;
		}
	}
	side = lay && lay->side;
	for (i = 0; i < n; i++) {
		cells[i].slot = order[i]->slot;
		cells[i].row = wm->zoomed && !side ? 0 : g.place[i].row;
		cells[i].col = wm->zoomed && !side ? 0 : g.place[i].col;
		cells[i].row_span = wm->zoomed && !side ? 1 :
				    g.place[i].row_span;
		cells[i].col_span = wm->zoomed && !side ? 1 :
				    g.place[i].col_span;
		cells[i].rows = fyai_ui_tile_rows(order[i]->surface,
						  order[i]->band);
		cells[i].head_rows = order[i]->head ? order[i]->head_rows : 0;
		cells[i].rows += cells[i].head_rows;
		cells[i].present = (int)order[i]->present;
		cells[i].screen = order[i]->surface != NULL;
		cells[i].band = !order[i]->surface && order[i]->band;
	}
	if (height <= 0) {
		rc = fyai_page_grid(fyai_workpane_manager_ctx(wm), &g, cells, n, 0, sep, sep_cols,
				    NULL, &rows);
		fyai_error_check(fyai_workpane_manager_ctx(wm), !rc, err_out,
				 "cannot size the work pane page grid");
		/* The pane ceiling bounds what the tiles ask for. */
		if (wm->resolved_max_rows > 0 && rows > wm->resolved_max_rows)
			height = wm->resolved_max_rows;
	}
	rc = fyai_page_grid_lead(fyai_workpane_manager_ctx(wm), &g, cells, n, height, sep, sep_cols,
				 side ? lead : NULL, out, rowsp);
	fyai_error_check(fyai_workpane_manager_ctx(wm), !rc, err_out,
			 "cannot build the work pane page grid");
	return 0;

err_out:
	return -1;
}

int fyai_workpane_tile_set_summary(struct fyai_workpane_manager *wm,
				   const struct fytim_surface *sf,
				   const char *title, enum fyai_ui_mark mark)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);
	char *copy;

	if (!t)
		return -1;
	copy = strndup(title ? title : "", title ? strcspn(title, "\n") : 0);
	fyai_error_check(fyai_workpane_manager_ctx(wm), copy, err_out,
			 "cannot keep the title of a tile");
	free(t->title);
	t->title = copy;
	t->mark = mark;
	return 0;

err_out:
	return -1;
}

/* The longest last line of a panel row, in bytes of UTF-8. */
#define WORKPANE_PANEL_LAST 120

void fyai_workpane_tile_set_agent(struct fyai_workpane_manager *wm,
				  const struct fytim_surface *sf, bool agent)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (t)
		t->agent = agent;
}

/* Whether @t is listed with the agents, else with the shells after them. */
static bool workpane_tile_agent(const struct fyai_workpane_tile *t)
{
	return t->agent || t->kind == FYAI_WORKPANE_TILE_AGENT ||
	       t->kind == FYAI_WORKPANE_TILE_AGENT_VIEW;
}

void fyai_panel_list_init(struct fyai_panel_list *pl,
			  const char *const *marks, int mark_cols,
			  const char *blank, int cols, int max)
{
	memset(pl, 0, sizeof(*pl));
	pl->marks = marks;
	pl->mark_cols = mark_cols;
	pl->blank = blank;
	pl->cols = cols;
	pl->max = max;
}

int fyai_panel_list_add(struct fyai_panel_list *pl, enum fyai_ui_mark mark,
			const char *title, char *last)
{
	struct fyai_buf line = { 0 };
	char *esc = NULL, *dst;
	const char *glyph, *src;
	size_t len;
	int room, rc;

	pl->count++;
	if (mark == FYAI_UI_MARK_RUNNING)
		pl->blinks = true;
	/* The last line counts the lines left out. */
	if (pl->max > 0 && pl->shown >= pl->max - 1 && pl->count > 1)
		return 0;
	glyph = pl->marks ? pl->marks[mark] : NULL;
	if (last) {
		/* The blanks of a screen row are not text: one blank separates
		 * words, and none stands at the ends. */
		for (src = last, dst = last; *src; src++)
			if (*src != ' ' || (dst > last && dst[-1] != ' '))
				*dst++ = *src;
		while (dst > last && dst[-1] == ' ')
			dst--;
		*dst = '\0';
		len = strlen(last);
		if (len > WORKPANE_PANEL_LAST) {
			len = WORKPANE_PANEL_LAST;
			while (len && ((unsigned char)last[len] & 0xc0) == 0x80)
				len--;
			last[len] = '\0';
		}
		esc = *last ? markdown_ui_escape(last) : NULL;
	}
	rc = fyai_buf_append(&line, fy_str_empty(title) ? "**work**" : title) ||
	     (esc && (fyai_buf_append(&line, " \u2014 ") ||
		      fyai_buf_append(&line, esc)));
	/* The lines are rows of one paragraph: the mark stands in the gutter,
	 * and a row never wraps. */
	if (!rc && pl->out.len)
		rc = fyai_buf_append(&pl->out, "\\\n");
	if (!rc)
		rc = fyai_buf_append(&pl->out, glyph ? glyph : "");
	room = pl->cols - pl->mark_cols - 1;
	if (!rc && room > 1 &&
	    fyai_chrome_markup_cols(line.data, NULL, 0) > room) {
		(void)fyai_chrome_markup_cols(line.data, &pl->out, room - 1);
		rc = fyai_buf_append(&pl->out, "\u2026");
	} else if (!rc) {
		rc = fyai_buf_append(&pl->out, line.data);
	}
	if (!rc)
		pl->shown++;
	free(line.data);
	free(esc);
	return rc ? -1 : 0;
}

char *fyai_panel_list_finish(struct fyai_panel_list *pl)
{
	char more[64];
	int rc = 0;

	if (pl->count > pl->shown) {
		snprintf(more, sizeof(more), "\u2026 %d more",
			 pl->count - pl->shown);
		rc = (pl->out.len && fyai_buf_append(&pl->out, "\\\n")) ||
		     fyai_buf_append(&pl->out, pl->blank ? pl->blank : "") ||
		     fyai_buf_append(&pl->out, more);
	}
	if (!rc && pl->out.len)
		rc = fyai_buf_append(&pl->out, "\n");
	if (rc || !pl->count) {
		free(pl->out.data);
		pl->out.data = NULL;
	}
	return pl->out.data;
}

int fyai_workpane_panel_add(const struct fyai_workpane_manager *wm,
			    bool agents, struct fyai_panel_list *pl)
{
	const struct fyai_workpane_tile *t;
	char *last;
	int rc = 0;

	if (!wm)
		return 0;
	for_each_tile(t, wm) {
		if (rc || !t->overflow || workpane_tile_agent(t) != agents)
			continue;
		last = t->ops && t->ops->last_line ?
		       t->ops->last_line(t->owner) : NULL;
		rc = fyai_panel_list_add(pl, t->mark, t->title, last);
		free(last);
	}
	return rc;
}

void fyai_workpane_set_room(struct fyai_workpane_manager *wm, int rows)
{
	if (wm)
		wm->room = rows > 0 ? rows : 0;
}

void fyai_workpane_overflow_all(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t;

	if (!wm)
		return;
	for_each_tile(t, wm)
		t->overflow = t->surface || t->band;
}

struct fytim_workpane *fyai_workpane_pane(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->pane : NULL;
}

void fyai_workpane_release(struct fyai_workpane_manager *wm)
{
	if (!wm)
		return;
	if (wm->refs > 0)
		wm->refs--;
	if (wm->refs > 0 || !wm->pane)
		return;
	fytim_workpane_destroy(wm->pane);
	wm->pane = NULL;
	wm->focused = NULL;
	wm->zoomed = NULL;
	wm->mode = FYAI_WORKPANE_NORMAL;
	wm->resolved_max_rows = -1;
}

static int workpane_add(struct fyai_workpane_manager *wm,
			struct fytim_surface *sf, struct fytim_workband *band,
			enum fyai_workpane_tile_kind kind, void *owner,
			const struct fyai_workpane_tile_ops *ops,
			int preferred_rows, int max_rows)
{
	struct fyai_workpane_tile **tailp;
	struct fyai_workpane_tile *t;

	if (!wm)
		return -1;
	fyai_error_check(fyai_workpane_manager_ctx(wm), sf || band, err_out,
			 "workpane: register with neither a surface nor a band");
	t = calloc(1, sizeof(*t));
	if (!t)
		return -1;
	t->surface = sf;
	t->band = band;
	t->kind = kind;
	t->owner = owner;
	t->ops = ops;
	t->preferred_rows = preferred_rows;
	t->max_rows = max_rows;
	t->selectable = sf != NULL;
	t->slot = ++wm->next_slot;
	/* A slot names a component of the display. Without a display the
	 * surface is an identity only and is not dereferenced. */
	if (wm->ft)
		fyai_ui_tile_bind(sf, band, t->slot);
	/* Keep registration order: main layouts select the oldest tile. */
	tailp = &wm->tiles;
	while (*tailp)
		tailp = &(*tailp)->next;
	*tailp = t;
	wm->layout_pending = true;
	return 0;
err_out:
	return -1;
}

int fyai_workpane_register(struct fyai_workpane_manager *wm,
			   struct fytim_surface *sf,
			   enum fyai_workpane_tile_kind kind, void *owner,
			   const struct fyai_workpane_tile_ops *ops,
			   int preferred_rows, int max_rows)
{
	return workpane_add(wm, sf, NULL, kind, owner, ops, preferred_rows,
			    max_rows);
}

int fyai_workpane_register_band(struct fyai_workpane_manager *wm,
				struct fytim_workband *band,
				enum fyai_workpane_tile_kind kind, void *owner)
{
	int rc;

	rc = workpane_add(wm, NULL, band, kind, owner, NULL, 0, 0);
	if (!rc)
		fyai_workpane_reconcile(wm);
	return rc;
}

void fyai_workpane_band_set_ops(struct fyai_workpane_manager *wm,
				struct fytim_workband *band,
				const struct fyai_workpane_tile_ops *ops,
				void *owner)
{
	struct fyai_workpane_tile *t = workpane_band_tile(wm, band);

	if (!t)
		return;
	t->ops = ops;
	t->owner = owner;
}

static void workpane_drop(struct fyai_workpane_manager *wm,
			  struct fyai_workpane_tile *t)
{
	struct fyai_workpane_tile **pp;

	for (pp = &wm->tiles; *pp; pp = &(*pp)->next) {
		if (*pp != t)
			continue;
		*pp = t->next;
		workpane_tile_free(t);
		wm->layout_pending = true;
		return;
	}
}

void fyai_workpane_unregister(struct fyai_workpane_manager *wm,
			      struct fytim_surface *sf)
{
	struct fyai_workpane_tile *t;

	t = workpane_tile(wm, sf);
	if (!t)
		return;
	/* Retiring a tile also clears its focus and zoom state. */
	if (wm->focused == sf)
		fyai_workpane_clear_focus(wm);
	if (wm->zoomed == sf)
		fyai_workpane_clear_zoom(wm);
	workpane_drop(wm, t);
}

void fyai_workpane_slot_return(struct fyai_workpane_manager *wm,
			      struct fytim_surface *sf)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (t && t->slot && t->slot == wm->next_slot) {
		wm->next_slot--;
		t->slot = 0;
	}
}

void fyai_workpane_unregister_band(struct fyai_workpane_manager *wm,
				   struct fytim_workband *band)
{
	struct fyai_workpane_tile *t;

	if (!wm || !band)
		return;
	for_each_tile(t, wm)
		if (t->band == band) {
			workpane_drop(wm, t);
			return;
		}
}

void *fyai_workpane_tile_owner(const struct fyai_workpane_manager *wm,
			       const struct fytim_surface *sf,
			       enum fyai_workpane_tile_kind *kindp)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t)
		return NULL;
	if (kindp)
		*kindp = t->kind;
	return t->owner;
}

void *fyai_workpane_tile_owner_of(const struct fyai_workpane_manager *wm,
				  const struct fytim_surface *sf,
				  const struct fyai_workpane_tile_ops *ops)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	return t && t->ops == ops ? t->owner : NULL;
}

bool fyai_workpane_keys_deliver(struct fyai_workpane_manager *wm,
				const char *data, size_t len)
{
	if (!wm || !wm->focused || !wm->keys_cb || !data || !len)
		return false;
	wm->keys_cb(wm->keys_user, data, len);
	return true;
}

void fyai_workpane_set_keys_router(struct fyai_workpane_manager *wm,
				   fyai_ui_keys_fn cb, void *user)
{
	if (!wm)
		return;
	wm->keys_cb = cb;
	wm->keys_user = user;
}

void fyai_workpane_tile_set_selectable(struct fyai_workpane_manager *wm,
				       struct fytim_surface *sf, bool ok)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (t)
		t->selectable = ok;
}

struct fytim_surface *
fyai_workpane_focused(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->focused : NULL;
}

void fyai_workpane_clear_focus(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t;
	struct fytim_surface *sf;

	if (!wm || !wm->focused)
		return;
	sf = wm->focused;
	wm->focused = NULL;
	/* Chrome and key routing belong to the display; focus does not. */
	if (fyai_ui_active(fyai_workpane_manager_ctx(wm))) {
		fyai_chrome_focus(fyai_workpane_manager_ctx(wm), sf, false);
		(void)fyai_ui_surface_keys(fyai_workpane_manager_ctx(wm), sf, false, NULL, NULL);
	}
	t = workpane_tile(wm, sf);
	if (t && t->ops && t->ops->focus_changed)
		t->ops->focus_changed(t->owner, false);
	fyai_ui_wake(fyai_workpane_manager_ctx(wm));
}

void fyai_workpane_tile_set_regions(struct fyai_workpane_manager *wm,
				    struct fytim_surface *sf,
				    struct markdown_region *regions,
				    size_t count)
{
	struct fyai_workpane_tile *t;

	t = workpane_tile(wm, sf);
	if (!t) {
		markdown_regions_free(regions, count);
		return;
	}
	markdown_regions_free(t->regions, t->nregions);
	t->regions = regions;
	t->nregions = regions ? count : 0;
}

const char *fyai_workpane_tile_region_at(const struct fyai_workpane_manager *wm,
					 const struct fytim_surface *sf,
					 size_t row, int col)
{
	const struct fyai_workpane_tile *t;
	size_t i;

	t = workpane_tile(wm, sf);
	for (i = 0; t && i < t->nregions; i++) {
		if (t->regions[i].row == row && col >= t->regions[i].col &&
		    col < t->regions[i].col + t->regions[i].width)
			return t->regions[i].id;
	}
	return NULL;
}

void fyai_workpane_set_focus(struct fyai_workpane_manager *wm,
			     struct fytim_surface *sf)
{
	struct fyai_workpane_tile *t;

	if (!wm || !sf)
		return;
	t = workpane_tile(wm, sf);
	assert(t != NULL);
	if (!t)
		return;
	if (wm->focused == sf)
		return;
	/* Focusing a tile reveals a hidden pane. */
	if (wm->hidden)
		fyai_workpane_set_hidden(wm, false);
	fyai_workpane_clear_focus(wm);
	/* A headless pane has no keys to route. */
	if (fyai_ui_active(fyai_workpane_manager_ctx(wm))) {
		if (!(t->ops && t->ops->addressed &&
		      t->ops->addressed(t->owner)) &&
		    fyai_ui_surface_keys(fyai_workpane_manager_ctx(wm), sf,
					 true, wm->keys_cb, wm->keys_user))
			return;
		fyai_chrome_focus(fyai_workpane_manager_ctx(wm), sf, true);
	}
	wm->focused = sf;
	if (t->ops && t->ops->focus_changed)
		t->ops->focus_changed(t->owner, true);
	fyai_ui_wake(fyai_workpane_manager_ctx(wm));
}

/* Return true if @t is a visible live tile that can receive keyboard focus. */
static bool workpane_tile_focusable(const struct fyai_workpane_manager *wm,
				    const struct fyai_workpane_tile *t)
{
	if (!t->surface || !t->selectable || t->minimized)
		return false;
	if (wm->zoomed)
		return t->surface == wm->zoomed;
	return t->present != FYAI_WORKPANE_PRESENT_HIDDEN;
}

int fyai_workpane_screen_order(struct fyai_workpane_manager *wm,
			       struct fytim_surface **out, int max)
{
	struct fyai_workpane_tile_info info[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_tile *order[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_place key[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_place kp;
	struct fyai_workpane_tile *kt;
	struct fyai_workpane_grid g;
	int n, i, j, count = 0;
	bool placed;

	if (!wm || !out || max < 1 || wm->hidden)
		return 0;
	n = workpane_tile_infos(wm, info, order);
	if (n < 1)
		return 0;
	placed = !fyai_workpane_place(wm, info, n, &g);
	for (i = 0; i < n; i++) {
		memset(&key[i], 0, sizeof(key[i]));
		/* Fall back to creation order when placement fails. */
		key[i].row = placed ? g.place[i].row : i;
		key[i].col = placed ? g.place[i].col : 0;
	}
	/* Sort by row and column while preserving creation order for ties. */
	for (i = 1; i < n; i++) {
		kp = key[i];
		kt = order[i];
		for (j = i - 1; j >= 0 &&
		     (key[j].row > kp.row ||
		      (key[j].row == kp.row && key[j].col > kp.col)); j--) {
			key[j + 1] = key[j];
			order[j + 1] = order[j];
		}
		key[j + 1] = kp;
		order[j + 1] = kt;
	}
	for (i = 0; i < n && count < max; i++)
		if (workpane_tile_focusable(wm, order[i]))
			out[count++] = order[i]->surface;
	return count;
}

bool fyai_workpane_focus_next(struct fyai_workpane_manager *wm)
{
	struct fytim_surface *tiles[FYAI_WORKPANE_TILES_MAX];
	struct fytim_surface *next = NULL;
	int n, i;

	if (!wm)
		return false;
	/* Cycle through tiles in screen order, then return to the prompt. */
	n = fyai_workpane_screen_order(wm, tiles, FYAI_WORKPANE_TILES_MAX);
	if (!wm->focused) {
		next = n > 0 ? tiles[0] : NULL;
	} else {
		for (i = 0; i < n && tiles[i] != wm->focused; i++)
			;
		/* Restart at the first tile if the focused tile is no longer visible. */
		if (i == n)
			next = n > 0 ? tiles[0] : NULL;
		else if (i + 1 < n)
			next = tiles[i + 1];
	}
	if (!next) {
		/* The cycle ends at the prompt. */
		if (!wm->focused)
			return false;
		fyai_workpane_clear_focus(wm);
		return true;
	}
	fyai_workpane_set_focus(wm, next);
	return wm->focused == next;
}

void fyai_workpane_set_hidden(struct fyai_workpane_manager *wm, bool hidden)
{
	if (!wm || wm->hidden == hidden)
		return;
	wm->hidden = hidden;
	/* Keys do not go to a program the user cannot see. */
	if (hidden && wm->focused)
		fyai_workpane_clear_focus(wm);
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

bool fyai_workpane_hidden(const struct fyai_workpane_manager *wm)
{
	return wm && wm->hidden;
}

int fyai_workpane_set_minimized(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, bool minimized)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t)
		return -1;
	if (t->minimized == minimized)
		return 0;
	t->minimized = minimized;
	/* A tile that is only a head holds no keys and is not the pane. */
	if (minimized && wm->focused == sf)
		fyai_workpane_clear_focus(wm);
	if (minimized && wm->zoomed == sf) {
		wm->zoomed = NULL;
		wm->mode = FYAI_WORKPANE_NORMAL;
	}
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
	return 0;
}

bool fyai_workpane_minimized(const struct fyai_workpane_manager *wm,
			     const struct fytim_surface *sf)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	return t && t->minimized;
}

struct fytim_surface *
fyai_workpane_zoomed(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->zoomed : NULL;
}

int fyai_workpane_set_zoom(struct fyai_workpane_manager *wm,
			   struct fytim_surface *sf)
{
	if (!wm || !sf)
		return -1;
	assert(workpane_tile(wm, sf) != NULL);
	if (!workpane_tile(wm, sf))
		return -1;
	wm->zoomed = sf;
	wm->mode = FYAI_WORKPANE_ZOOMED;
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
	return 0;
}

void fyai_workpane_clear_zoom(struct fyai_workpane_manager *wm)
{
	if (!wm || !wm->zoomed)
		return;
	wm->zoomed = NULL;
	wm->mode = FYAI_WORKPANE_NORMAL;
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

void fyai_workpane_terminal_resize(struct fyai_workpane_manager *wm, int rows,
				   int cols)
{
	if (!wm || rows <= 0 || cols <= 0)
		return;
	if (rows == wm->terminal_rows && cols == wm->terminal_cols)
		return;
	wm->terminal_rows = rows;
	wm->terminal_cols = cols;
	/* Recalculate fractional dispositions after terminal resize. */
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

void fyai_workpane_set_disposition(struct fyai_workpane_manager *wm,
				   enum fyai_workpane_disposition d,
				   int fixed_rows)
{
	if (!wm)
		return;
	wm->disposition = d;
	wm->fixed_rows = d == FYAI_WORKPANE_FIXED ? fixed_rows : 0;
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

enum fyai_workpane_disposition
fyai_workpane_disposition(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->disposition : FYAI_WORKPANE_FULL;
}

int fyai_workpane_resolved_rows(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->resolved_max_rows : 0;
}

int fyai_workpane_tile_preferred_rows(const struct fyai_workpane_manager *wm,
				      const struct fytim_surface *sf)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	return t ? t->preferred_rows : 0;
}

void fyai_workpane_cycle_disposition(struct fyai_workpane_manager *wm)
{
	struct fyai_cfg *cfg;

	if (!wm)
		return;
	cfg = fyai_workpane_manager_ctx(wm)->cfg;
	cfg->work_zoom_fixed_rows = 0;
	wm->fixed_rows = 0;
	switch (wm->disposition) {
	case FYAI_WORKPANE_FULL:
		wm->disposition = FYAI_WORKPANE_HALF;
		break;
	case FYAI_WORKPANE_HALF:
		wm->disposition = FYAI_WORKPANE_QUARTER;
		break;
	case FYAI_WORKPANE_QUARTER:
	case FYAI_WORKPANE_FIXED:
		wm->disposition = FYAI_WORKPANE_FULL;
		break;
	}
	cfg->work_zoom_rows = workpane_disposition_name(wm->disposition);
	fyai_report(fyai_workpane_manager_ctx(wm), "work pane height: %s", cfg->work_zoom_rows);
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

/*
 * The standard arrangements. A policy is given the tiles in registration
 * order, so the first is the oldest, which is the one a main-tile layout
 * gives the room to. Columns are as many as keep every tile at the minimum
 * width, and never more than a square arrangement needs.
 */
static int workpane_auto_cols(const struct fyai_workpane_manager *wm, int n)
{
	int min = fyai_workpane_manager_ctx(wm)->cfg->work_min_tile_cols;
	int fit, sq, cols;

	fit = min > 0 ? wm->terminal_cols / min : n;
	if (fit < 1)
		fit = 1;
	for (sq = 1; sq * sq < n; sq++)
		;
	cols = fit < sq ? fit : sq;
	if (cols < 1)
		cols = 1;
	if (cols > n)
		cols = n;
	return cols;
}

/*
 * Place @n tiles in reading order over @cols columns, and let the tiles of a
 * short last row share the columns it leaves. A screen is a share of the
 * pane, not a cell of a square that happens to have one spare: three tiles
 * are two and a wide one, never two and a hole.
 */
static void workpane_place_rows(int n, int cols,
				struct fyai_workpane_grid *g)
{
	int rows, last, base, extra, span;
	int i, col = 0;

	if (cols < 1)
		cols = 1;
	rows = (n + cols - 1) / cols;
	last = n - (rows - 1) * cols;	/* tiles on the last row */
	base = cols / last;
	extra = cols % last;

	g->rows = rows;
	g->cols = cols;
	for (i = 0; i < n; i++) {
		g->place[i].row = i / cols;
		g->place[i].col = i % cols;
		g->place[i].row_span = g->place[i].col_span = 1;
	}
	if (last == cols)
		return;
	/* Fill the final row across the available columns. */
	for (i = n - last; i < n; i++) {
		span = base + (n - i <= extra ? 1 : 0);

		g->place[i].row = rows - 1;
		g->place[i].col = col;
		g->place[i].col_span = span;
		col += span;
	}
}

static int workpane_place_work(const struct fyai_workpane_manager *wm, int n,
			       enum fyai_workpane_layout layout,
			       struct fyai_workpane_grid *g)
{
	int i, cols;

	switch (layout) {
	case FYAI_WORKPANE_LAYOUT_STACK:
		g->rows = n;
		g->cols = 1;
		for (i = 0; i < n; i++) {
			g->place[i].row = i;
			g->place[i].col = 0;
			g->place[i].row_span = g->place[i].col_span = 1;
		}
		return 0;
	case FYAI_WORKPANE_LAYOUT_COLUMNS:
		cols = wm->columns > 0 ? wm->columns : 1;
		if (cols > n)
			cols = n;
		workpane_place_rows(n, cols, g);
		return 0;
	case FYAI_WORKPANE_LAYOUT_MAIN_TOP:
		/* The oldest tile spans the top row. */
		if (n < 2)
			return -1;
		g->rows = 2;
		g->cols = n - 1;
		g->place[0].row = 0;
		g->place[0].col = 0;
		g->place[0].row_span = 1;
		g->place[0].col_span = g->cols;
		for (i = 1; i < n; i++) {
			g->place[i].row = 1;
			g->place[i].col = i - 1;
			g->place[i].row_span = g->place[i].col_span = 1;
		}
		return 0;
	case FYAI_WORKPANE_LAYOUT_MAIN_LEFT:
		/* The oldest tile spans the left column. */
		if (n < 2)
			return -1;
		g->rows = n - 1;
		g->cols = 2;
		g->place[0].row = 0;
		g->place[0].col = 0;
		g->place[0].row_span = g->rows;
		g->place[0].col_span = 1;
		for (i = 1; i < n; i++) {
			g->place[i].row = i - 1;
			g->place[i].col = 1;
			g->place[i].row_span = g->place[i].col_span = 1;
		}
		return 0;
	case FYAI_WORKPANE_LAYOUT_AUTO:
		/* Use the widest readable arrangement without empty cells. */
		workpane_place_rows(n, workpane_auto_cols(wm, n), g);
		return 0;
	case FYAI_WORKPANE_LAYOUT_CUSTOM:
		break;
	}
	return -1;
}

/*
 * Place the work by the chosen layout, then give each notice a row of its
 * own beneath it. A report is full width because it is read as text, and it
 * goes under the work because the work is what the user is watching.
 */
/*
 * Place @nm minimized tiles below the screens in header-height rows. Fill
 * each row and divide a partial final row across all columns. If there are no
 * screens, create one column per minimized tile.
 */
static int workpane_place_minimized(struct fyai_workpane_grid *g,
				    const int *idx, int nm)
{
	int i, j, row, cols, per, span, left;

	if (nm < 1)
		return 0;
	if (g->cols < 1)
		g->cols = nm < FYAI_WORKPANE_GRID_MAX ? nm : FYAI_WORKPANE_GRID_MAX;
	cols = g->cols;
	for (i = 0; i < nm; i += cols) {
		row = g->rows++;
		if (row >= FYAI_WORKPANE_GRID_MAX)
			return -1;
		g->row_size[row] = FYAI_WORKPANE_TRACK_FIT;
		per = nm - i < cols ? nm - i : cols;
		left = cols;
		for (j = 0; j < per; j++) {
			span = j == per - 1 ? left : cols / per;
			g->place[idx[i + j]].row = row;
			g->place[idx[i + j]].col = cols - left;
			g->place[idx[i + j]].row_span = 1;
			g->place[idx[i + j]].col_span = span;
			left -= span;
		}
	}
	return 0;
}

static int workpane_place_standard(const struct fyai_workpane_manager *wm,
				   const struct fyai_workpane_tile_info *info,
				   int n, struct fyai_workpane_grid *g)
{
	int order[FYAI_WORKPANE_TILES_MAX];
	int notices[FYAI_WORKPANE_TILES_MAX];
	int minimized[FYAI_WORKPANE_TILES_MAX];
	int i, row, work = 0, nn = 0, nm = 0, rc;

	memset(g, 0, sizeof(*g));
	for (i = 0; i < n; i++) {
		if (!fyai_workpane_kind_is_work(info[i].kind))
			notices[nn++] = i;
		else if (info[i].minimized)
			minimized[nm++] = i;
		else
			order[work++] = i;
	}
	if (work > 0) {
		rc = workpane_place_work(wm, work, wm->layout, g);
		if (rc)
			return rc;
		/* The placements came back in work order; spread them back
		 * over the tiles they belong to. */
		for (i = work - 1; i >= 0; i--)
			g->place[order[i]] = g->place[i];
	}
	rc = workpane_place_minimized(g, minimized, nm);
	if (rc)
		return rc;
	if (nn < 1)
		return 0;
	/* Notices span the work grid. */
	if (g->cols < 1)
		g->cols = 1;
	for (i = 0; i < nn; i++) {
		row = g->rows + i;
		g->place[notices[i]].row = row;
		g->place[notices[i]].col = 0;
		g->place[notices[i]].row_span = 1;
		g->place[notices[i]].col_span = g->cols;
		/* Reports fit their content; work tiles share remaining rows. */
		if (row < FYAI_WORKPANE_GRID_MAX)
			g->row_size[row] = FYAI_WORKPANE_TRACK_FIT;
	}
	g->rows += nn;
	if (g->rows > FYAI_WORKPANE_GRID_MAX)
		return -1;
	return 0;
}

/* Describe tiles to a policy in registration order. */
static int workpane_tile_infos(const struct fyai_workpane_manager *wm,
			       struct fyai_workpane_tile_info *info,
			       struct fyai_workpane_tile **order)
{
	struct fyai_workpane_tile *t;
	int n = 0;

	for_each_tile(t, wm) {
		/* A band is a tile like any other: it is placed, and it is
		 * what a notice is drawn in. */
		if ((!t->surface && !t->band) || n >= FYAI_WORKPANE_TILES_MAX)
			continue;
		info[n].kind = t->kind;
		info[n].preferred_rows = t->preferred_rows;
		info[n].focused = wm->focused == t->surface;
		info[n].minimized = t->minimized;
		order[n] = t;
		n++;
	}
	return n;
}

int fyai_workpane_place(struct fyai_workpane_manager *wm,
			const struct fyai_workpane_tile_info *info, int n,
			struct fyai_workpane_grid *out)
{
	struct fyai_workpane_tile_info own[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_tile *order[FYAI_WORKPANE_TILES_MAX];
	int rc;

	if (!wm || !out)
		return -1;
	if (!info) {
		n = workpane_tile_infos(wm, own, order);
		info = own;
	}
	if (n < 1 || n > FYAI_WORKPANE_TILES_MAX)
		return -1;
	memset(out, 0, sizeof(*out));
	if (wm->layout == FYAI_WORKPANE_LAYOUT_CUSTOM) {
		if (!wm->policy)
			return -1;
		rc = wm->policy(wm->policy_user, info, n, wm->terminal_rows,
				wm->terminal_cols, out);
	} else {
		rc = workpane_place_standard(wm, info, n, out);
	}
	/* Fall back when the policy returns no usable placement. */
	if (rc || out->rows < 1 || out->cols < 1 ||
	    out->rows > FYAI_WORKPANE_GRID_MAX ||
	    out->cols > FYAI_WORKPANE_GRID_MAX)
		return -1;
	return 0;
}

/*
 * Apply the arrangement to the pane. A layout this program states becomes an
 * explicit grid; AUTO leaves the pane to solve its own.
 */
static void workpane_apply_layout(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile_info info[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_tile *order[FYAI_WORKPANE_TILES_MAX];
	struct fyai_workpane_grid g;
	int n, i;

	n = workpane_tile_infos(wm, info, order);
	if (n < 1 || fyai_workpane_place(wm, info, n, &g)) {
		(void)fytim_workpane_set_grid(wm->pane, 0, 0);
		return;
	}
	if (fytim_workpane_set_grid(wm->pane, g.rows, g.cols) != FYTIM_OK) {
		(void)fytim_workpane_set_grid(wm->pane, 0, 0);
		return;
	}
	for (i = 0; i < g.rows; i++)
		(void)fytim_workpane_set_row_size(wm->pane, i, g.row_size[i]);
	for (i = 0; i < g.cols; i++)
		(void)fytim_workpane_set_col_size(wm->pane, i, g.col_size[i]);
	for (i = 0; i < n; i++) {
		int rs = g.place[i].row_span > 0 ? g.place[i].row_span : 1;
		int cs = g.place[i].col_span > 0 ? g.place[i].col_span : 1;

		/* A placement the grid cannot hold leaves the tile to the free
		 * cells, which is what the pane does with an unplaced tile. */
		if (order[i]->surface)
			(void)fytim_surface_set_cell(order[i]->surface,
						     g.place[i].row,
						     g.place[i].col, rs, cs);
		else
			(void)fytim_workband_set_cell(order[i]->band,
						      g.place[i].row,
						      g.place[i].col, rs, cs);
	}
}

/* Select the presentation for the tile grant. */
static enum fyai_workpane_present
workpane_present_for(const struct fyai_workpane_tile *t, int rows, int cols)
{
	const struct fyai_workpane_ladder *l = &t->ladder;

	if (rows < 1 || cols < 1)
		return FYAI_WORKPANE_PRESENT_HIDDEN;
	/* A tile without thresholds always draws its program. */
	if (l->full_rows < 1 && l->full_cols < 1 && l->output_rows < 1)
		return FYAI_WORKPANE_PRESENT_FULL;
	if ((l->full_rows < 1 || rows >= l->full_rows) &&
	    (l->full_cols < 1 || cols >= l->full_cols))
		return FYAI_WORKPANE_PRESENT_FULL;
	if (l->output_rows > 0 && rows >= l->output_rows)
		return FYAI_WORKPANE_PRESENT_OUTPUT;
	return FYAI_WORKPANE_PRESENT_HEAD;
}

enum fyai_workpane_present
fyai_workpane_present_at(const struct fyai_workpane_manager *wm,
			 const struct fytim_surface *sf, int rows, int cols)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t)
		return FYAI_WORKPANE_PRESENT_HIDDEN;
	return workpane_present_for(t, rows, cols);
}

void fyai_workpane_set_layout(struct fyai_workpane_manager *wm,
			      enum fyai_workpane_layout layout, int columns)
{
	if (!wm)
		return;
	wm->layout = layout;
	wm->columns = columns;
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

void fyai_workpane_set_position(struct fyai_workpane_manager *wm,
				enum fyai_workpane_pos pos)
{
	if (!wm)
		return;
	wm->position = pos;
	if (wm->pane)
		(void)fytim_workpane_set_place(wm->pane,
				pos == FYAI_WORKPANE_POS_BELOW ?
				FYTIM_WORKPANE_BELOW_PROMPT :
				FYTIM_WORKPANE_ABOVE_PROMPT);
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

enum fyai_workpane_pos
fyai_workpane_position(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->position : FYAI_WORKPANE_POS_ABOVE;
}

enum fyai_workpane_layout
fyai_workpane_layout(const struct fyai_workpane_manager *wm)
{
	return wm ? wm->layout : FYAI_WORKPANE_LAYOUT_AUTO;
}

void fyai_workpane_set_policy(struct fyai_workpane_manager *wm,
			      fyai_workpane_policy_fn fn, void *user)
{
	if (!wm)
		return;
	wm->policy = fn;
	wm->policy_user = user;
	wm->layout_pending = true;
	fyai_workpane_reconcile(wm);
}

void fyai_workpane_tile_set_ladder(struct fyai_workpane_manager *wm,
				   struct fytim_surface *sf,
				   const struct fyai_workpane_ladder *ladder)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	if (!t || !ladder)
		return;
	t->ladder = *ladder;
	wm->layout_pending = true;
}

enum fyai_workpane_present
fyai_workpane_tile_presentation(const struct fyai_workpane_manager *wm,
				const struct fytim_surface *sf)
{
	const struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	return t ? t->present : FYAI_WORKPANE_PRESENT_HIDDEN;
}

	/* Record one trace entry per reconciliation pass. */
static void workpane_trace(const struct fyai_workpane_manager *wm)
{
	const struct fyai_workpane_tile *t;

	if (!fyai_diag_trace_path(fyai_ctx_diag(fyai_workpane_manager_ctx(wm))))
		return;
	fyai_workpane_trace(fyai_workpane_manager_ctx(wm),
			    "terminal=%dx%d disposition=%s cap=%d "
			    "focused=%p zoomed=%p tiles=%d",
			    wm->terminal_rows, wm->terminal_cols,
			    workpane_disposition_name(wm->disposition),
			    wm->resolved_max_rows, (const void *)wm->focused,
			    (const void *)wm->zoomed, wm->refs);
	for_each_tile(t, wm)
		fyai_workpane_trace(fyai_workpane_manager_ctx(wm),
				    "tile=%p kind=%d preferred=%d "
				    "grant=%dx%d grid=%dx%d",
				    (const void *)t->surface, (int)t->kind,
				    t->preferred_rows, t->granted_rows,
				    t->granted_cols, t->grid_rows,
				    t->grid_cols);
}

void fyai_workpane_reconcile(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t;
	int cap, req;

	if (!wm || wm->reconciling)
		return;
	wm->reconciling = true;

	workpane_sample_size(wm);
	cap = fyai_workpane_resolve_rows(wm);
	wm->resolved_max_rows = cap;
	if (!wm->pane) {
		wm->reconciling = false;
		/* The last tile took the pane with it: the panel must stop
		 * counting it. The reconcile runs on each frame, so update the
		 * panel only for a change. */
		if (wm->layout_pending) {
			wm->layout_pending = false;
			fyai_ui_panel_update(fyai_workpane_manager_ctx(wm));
		}
		return;
	}

	/* Apply topology, arrangement, pane cap, and tile requests. */
	(void)fytim_workpane_set_hidden(wm->pane, wm->hidden);
	(void)fytim_workpane_set_zoom(wm->pane, wm->zoomed);
	/* A zoomed tile is one screen and needs no arrangement. */
	if (wm->zoomed)
		(void)fytim_workpane_set_grid(wm->pane, 0, 0);
	else
		workpane_apply_layout(wm);
	/* The layout library represents a full pane with an uncapped request. */
	(void)fytim_workpane_set_max_rows(wm->pane, cap);

	for_each_tile(t, wm) {
		req = t->preferred_rows;

		if (!t->surface)
			continue;
		/* A fill tile follows the pane, not its rendered content. */
		if (req < 0)
			req = wm->terminal_rows > 0 ? wm->terminal_rows : 0;
		(void)fyai_ui_surface_set_collapsed(t->surface, t->minimized);
		(void)fyai_ui_surface_request_rows(t->surface, req);
		(void)fyai_ui_surface_set_max_rows(t->surface, t->max_rows);
	}

	/* The cap counts the tiles of the reconciled state. */
	workpane_cap_update(wm);
	workpane_trace(wm);
	wm->layout_pending = false;
	wm->reconciling = false;
	/* Update the header panel after pane state changes. */
	fyai_ui_panel_update(fyai_workpane_manager_ctx(wm));
	fyai_ui_wake(fyai_workpane_manager_ctx(wm));
}

void fyai_workpane_layout_complete(struct fyai_workpane_manager *wm)
{
	struct fyai_workpane_tile *t;
	enum fyai_workpane_present p;
	int rows, cols;

	/* Preserve existing grants while the pane is hidden. */
	if (!wm || !wm->pane || wm->hidden)
		return;
	/* Grants must not alter layout requests. */
	for_each_tile(t, wm) {
		if (!t->surface) {
			/*
			 * A band wraps its rows at the width it renders at.
			 * Report a new width to the owner, which renders the
			 * rows again. The first grant releases a held paint.
			 * The width of a tile follows its column, not its
			 * rows, so the repaint does not change the next width.
			 */
			cols = fyai_ui_work_tile_cols(fyai_workpane_manager_ctx(wm), t->band);
			if (cols > 0 && cols != t->head_cols && t->ops &&
			    t->ops->repaint_head) {
				t->head_cols = cols;
				t->ops->repaint_head(t->owner);
			}
			continue;
		}
		cols = fyai_ui_surface_granted_cols(fyai_workpane_manager_ctx(wm), t->surface);
		rows = fyai_ui_surface_granted_rows(fyai_workpane_manager_ctx(wm), t->surface);
		/*
		 * What a tile draws follows the size it was given, so a screen
		 * too small to read becomes the one line that says whose it
		 * is. This is told even to a tile that was granted nothing.
		 */
		/* Minimized tiles render only their headers. */
		p = t->minimized ? FYAI_WORKPANE_PRESENT_HEAD :
		    workpane_present_for(t, rows, cols);
		if (p != t->present) {
			t->present = p;
			fyai_ui_surface_set_view(t->surface, (int)p);
			if (t->ops && t->ops->set_presentation)
				t->ops->set_presentation(t->owner, p);
		}
		if (cols > 0 && cols != t->head_cols && t->ops &&
		    t->ops->repaint_head) {
			t->head_cols = cols;
			t->ops->repaint_head(t->owner);
		}
		/* Preserve the program size so restoring the tile does not resize it. */
		if (cols < 1 || t->minimized || !t->ops || !t->ops->apply_grant)
			continue;
		t->granted_rows = rows;
		t->granted_cols = cols;
		t->ops->apply_grant(t->owner, rows, cols);
	}
	/* The counts of the cap follow the presentations just given. */
	workpane_cap_update(wm);
}

void fyai_workpane_grid_resized(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, int rows, int cols)
{
	struct fyai_workpane_tile *t = workpane_tile(wm, sf);

	/* An acknowledgement records what the grid is. It states no intent. */
	assert(!sf || t || !wm);
	if (!t || rows <= 0 || cols <= 0)
		return;
	t->grid_rows = rows;
	t->grid_cols = cols;
}
