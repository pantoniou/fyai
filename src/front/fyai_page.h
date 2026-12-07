/* SPDX-License-Identifier: MIT */
#ifndef FYAI_PAGE_H
#define FYAI_PAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "fyai.h"
#include "utils.h"

struct fyai_cfg;
struct fyai_ctx;
struct fytim;
struct fytim_page_region;
struct fytim_cell;
struct fymd_region;
struct fytim_surface;
struct fytim_workband;
struct markdown_region;
struct fyai_workpane_grid;
struct fyai_page;
struct fyai_page_keys;

/* A named action of the page: a click on an act or a bound key calls it with
 * the argument of the act, or "" for a key. */
struct fyai_page_action {
	const char *name;
	void (*fn)(struct fyai_ctx *ctx, const char *arg);
};

/*
 * The state that one frame of the page is built from. The strings are
 * borrowed for the call. header and status are UI Markdown that fyai wrote
 * from the configured templates, with their values escaped and in the colours
 * of the palette. hint is Markdown that fyai or the user configuration wrote;
 * activity may carry SGR, which is removed.
 */
/* One option of a question in the input area. */
struct fyai_page_ask_option {
	const char *label;
	const char *description;
	bool checked;		/* a many-choice question holds the option */
};

/* One line of the review that ends a series of questions. */
struct fyai_page_ask_review {
	const char *header;
	const char *answer;
};

/* The question that the input area shows. All text is borrowed. */
struct fyai_page_ask {
	const char *header;		/* the short label of the question */
	const char *question;
	const char *from;		/* the sub-agent that asks, or NULL */
	const struct fyai_page_ask_option *options;
	size_t noptions;
	size_t selected;		/* the option under the cursor */
	bool multi;			/* more than one option can be chosen */
	const char *bar;		/* the glyph of the bar of the selected option */
	size_t index, count;		/* question index of count, from 0 */
	/* The review step: every answer given, before they are sent. */
	bool review;
	const struct fyai_page_ask_review *lines;
	size_t nlines;
	int waiting;			/* the questions after these */
	/* The rendered rows of the preview of the option under the cursor. */
	const char *const *preview;
	int npreview;
	const char *preview_title;	/* the label of that option */
	/*
	 * Review sources for page panels: Markdown from the model and the
	 * unified diff made by fyai. Each panel renders at its assigned width.
	 */
	bool proposal;
	const char *proposal_text, *diff_text;
};

struct fyai_page_state {
	struct fyai_ctx *ctx;	/* diagnostic context for source construction */
	int screen_cols, screen_rows;
	const char *header;
	/* The header rendered to one row of SGR. */
	const char *header_row;
	/* The panel at the right edge of the header row, SGR fyai wrote, its
	 * columns, and its button, from the first column of the panel. */
	const char *header_right;
	int header_right_cols;
	/* The acts of the panel: the pane button and the results indicator. */
	const struct fytim_header_act *header_acts;
	size_t header_nacts;
	const char *elapsed;
	const char *activity;
	const char *hint;
	const char *status;
	/* The status rendered to one row of SGR. */
	const char *status_row;
	const char *cap;	/* UI Markdown of the pane cap row; fyai wrote it */
	/* UI Markdown of the pane, an fy-grid of tile slots fyai wrote, or
	 * NULL for one pane slot the terminal library lays out. */
	const char *pane_source;
	int tail_rows;	/* drawn by the view in fullscreen */
	/* The rows of the calls drawn at their place in the transcript, which
	 * an inline page draws under the tail: @tail_rows counts them. The
	 * rows are borrowed for the frame. */
	const char *const *block_lines;
	int block_nlines;
	/* A fullscreen page draws committed rows and the live tail in one region. */
	bool fullscreen;
	int transcript_rows;
	/* The view stands back from the end of the transcript: the header says
	 * so, and a click anywhere on the header row returns to the end. */
	bool transcript_scrolled;
	const char *const *transcript_lines;
	int transcript_nlines;
	/* The popup of a fullscreen page covers it while @popup_title is set:
	 * a heading, then @popup_rows rows, which @popup_lines hold, borrowed
	 * for the frame. */
	const char *popup_title;
	int popup_rows;
	const char *const *popup_lines;
	int popup_nlines;
	/* The glyphs of the theme for the buttons of the log: expand, collapse
	 * and close, which are the maximize, minimize and close of a tile. NULL
	 * takes the glyph a tile has without a palette. */
	/* One tile of the work pane holds the whole page of a fullscreen
	 * session: nothing else shows but a hint row. */
	bool pane_full;
	const char *glyph_expand, *glyph_collapse, *glyph_close;
	/* The compact log: a heading and @log_rows rows above the status, which
	 * @log_lines hold, borrowed for the frame. @log_rows is the rows asked
	 * for; the fit gives what the page can spare. It stands while
	 * @log_title is set and no popup covers the page. */
	const char *log_title;
	int log_rows;
	const char *const *log_lines;
	int log_nlines;
	/* The rows of a short result, which stand above the status. */
	const char *const *note_lines;
	int note_nlines;
	/*
	 * The rows of the todo list of the branch, which stand above the
	 * prompt. UI Markdown that fyai wrote from the stored list, borrowed
	 * for the frame. NULL when the branch holds no list.
	 */
	const char *todo_source;
	/* The rows @todo_source takes, and whether the panel is shown. */
	int todo_rows;
	bool todo_shown;
	/*
	 * Fleet member panel below todo: borrowed UI Markdown for the frame
	 * (or NULL), its rendered row count, and visibility flag.
	 */
	const char *fleet_source;
	int fleet_rows;
	bool fleet_shown;
	/*
	 * The work that has no room in the pane or the transcript, one line
	 * each: agents, then shells. It stands in the live panel under the
	 * fleet members. UI Markdown borrowed for the frame (or NULL), its
	 * rows, and whether it is shown.
	 */
	struct fyai_page_list {
		const char *source;
		int rows;
		bool shown;
	} work;
	/*
	 * The lines the user typed while a turn runs, which wait for the
	 * prompt and stand on top of the input area. UI Markdown, borrowed for
	 * the frame; NULL when none waits. @pending_rows is what it takes;
	 * fyai_page_fit() lowers it to fyai_page_pending_budget(), and the
	 * owner of the source then shows the newest lines that fit.
	 */
	const char *pending_source;
	int pending_rows;
	int pane_rows;
	bool pane_below;
	int prompt_rows;
	bool prompt_card;	/* the prompt stands on a card: two rows more */
	/* Paint and name the areas of the page, for a review. */
	bool review;
	/* The layout of the page document in use, or NULL for "band". In a
	 * side layout @pane_source is one fy-grid of the transcript or the
	 * tail beside the tiles, and the pane takes no rows of its own. */
	const char *layout;
	bool pane_side;
	bool completion;
	int gutter_cols;	/* columns of the status gutter */
	/* SGR pairs of the theme for the header and the status, or NULL. */
	const char *header_on, *header_off;
	const char *status_on, *status_off;
	/* The tiles that hold a surface, which the page draws onto the canvas.
	 * The page sets the grant of each. */
	struct fyai_page_tile *tiles;
	int ntiles;
	/* The SGR the chrome of a tile takes over dim, or NULL. */
	const char *band_chrome;
	/* The SGR of what the user acts on in the chrome of a tile: the marks,
	 * the arrows and the thumb of its bar. */
	const char *control_chrome;
	const char *input_focus;	/* the focused component of the page */
	const char *input_mode;	/* the mode of the input area, or "prompt" */
	/* The question of the input area in an ask mode, or NULL. */
	const struct fyai_page_ask *ask;
	/* The actions that the document may name, and where the keys of its
	 * active modes go, or NULL. */
	const struct fyai_page_action *actions;
	size_t nactions;
	struct fyai_page_keys *keys;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_page_state_ctx(const struct fyai_page_state *o)
{
	return o->ctx;
}

/* The keys that the active cases of a transcribed page bind. The names are
 * borrowed from the document, which lives as long as the page. */
#define FYAI_PAGE_KEYS_MAX 32
struct fyai_page_keys {
	struct {
		const char *name;
		const char *action;
	} key[FYAI_PAGE_KEYS_MAX];
	size_t count;
};

/*
 * One tile the page draws: its head in the slot "head:N" and the screen of
 * its surface in the slot "screen:N", with the margin and the ground of the
 * surface. The strings, @acts and @surface are borrowed for the call.
 */
struct fyai_page_tile {
	struct fyai_ctx *ctx;	/* diagnostic context for drawing this tile */
	unsigned int slot;
	struct fytim_surface *surface;
	struct fytim_workband *band;	/* a tile of text in the slot "text:N" */
	const char *rows;	/* the rendered head, no trailing newline, or NULL */
	const struct markdown_region *acts;	/* from the first cell of @rows */
	size_t nacts;
	const char *margin;	/* drawn at the left of each row, or NULL */
	int margin_cols;
	uint32_t ground;	/* FYTIM_COLOR_DEFAULT for no ground */
	int mix;		/* percent of @ground in a colour of the program */
	int content_rows;	/* the rows the screen asks for */
	unsigned int items;	/* FYAI_CHROME_*: the chrome the tile carries */
	bool scrolled;		/* a tile of text stays on @scroll_top */
	int scroll_top;		/* the first row of its content it shows */
	bool overflow;		/* set by the page: more content than rows */
	int bar_top;		/* set by the page: the row of the bar in the slot */
	int present;		/* enum fyai_workpane_present */
	/* Set by the page: the rows and the columns the screen was given. */
	int granted_rows, granted_cols;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_page_tile_ctx(const struct fyai_page_tile *o)
{
	return o->ctx;
}

/*
 * Format the status row of @st for the status slot: the activity mark
 * stripped of SGR and padded to gutter_cols, followed by status_row wrapped
 * in the status SGR pair on a single row. Return 0 on success, or -1.
 */
int fyai_page_status_row(const struct fyai_page_state *st,
			 struct fyai_buf *out);

/* Rows the chrome of @st takes: the header, the prompt block, the status
 * rows and the cap row. */
int fyai_page_chrome_rows(const struct fyai_page_state *st);

/*
 * The rows the waiting lines of @st may take at @height, with the blank row
 * above them: at most a third of the page, and never a row of the other
 * chrome. A budget of one row or less leaves no room for a line.
 */
int fyai_page_pending_budget(const struct fyai_page_state *st, int height);

/*
 * Fit @st to @height rows, as the band stack does: the chrome keeps its rows,
 * the pane takes what is left and the tail what the pane leaves. A height of
 * zero or less changes nothing.
 */
void fyai_page_fit(struct fyai_page_state *st, int height);

/* Reserve the measured document chrome before allocating conversation rows. */
int fyai_page_fit_document(struct fyai_page *pg, struct fyai_page_state *st,
			   int cols, int height);

/*
 * Append the page source for @st to @out: the page document, data/page.yaml,
 * transcribed with the state of @st. Every flag the document names is decided
 * from @st, and a node whose flag is not set is left out. Text of the state is
 * escaped, so it places no slot and no act. Returns 0, or -1 when memory runs
 * out or the document does not transcribe.
 */
int fyai_page_source(const struct fyai_page_state *st,
		     struct fyai_buf *out);

/*
 * Transcribe @doc, a page document with `page` and `pages`, with @state into
 * @out. Every act and every key must name one of the @n @actions, and a key
 * cannot be Ctrl-], Ctrl-T or Ctrl-Tab. The keys of the switch cases that are
 * transcribed go to @keys when it is not NULL. With @review, each row starts
 * with an fy-mark "review:AREA": the flag that shows it, else its page.
 * Returns 0, or -1 for a document that does not transcribe.
 */
int fyai_page_transcribe(struct fyai_ctx *ctx, fy_generic doc,
			 fy_generic state,
			 const struct fyai_page_action *actions, size_t n,
			 struct fyai_buf *out,
			 struct fyai_page_keys *keys, bool review);

/*
 * Check @doc as a page document: walk every case of every switch, every node
 * whatever its flag, and the body of every each once, whatever the state.
 * Every act and every key must name one of the @n @actions. Returns 0, or -1
 * with the first reason in @why.
 */
int fyai_page_check(fy_generic doc, const struct fyai_page_action *actions,
		    size_t n, char *why, size_t why_size);

/*
 * Check the embedded page document against data/page.schema.yaml. The action
 * names are not checked: only the input area knows them. Returns 0, or -1 with
 * the reason in @why.
 */
int fyai_page_check_embedded(char *why, size_t size);

/*
 * Load the page document of the file @path into @gb: parse it, validate it
 * against data/page.schema.yaml, and check it with @actions. Returns the
 * document, or fy_invalid with the reason in @why.
 */
fy_generic fyai_page_load(struct fy_generic_builder *gb, const char *path,
			  const struct fyai_page_action *actions, size_t n,
			  char *why, size_t why_size);

/* The state of @st that the page document names, built in @gb. */
fy_generic fyai_page_state_generic(struct fy_generic_builder *gb,
				   const struct fyai_page_state *st);

/* The action named by the @len bytes of @name in @actions, or NULL. */
const struct fyai_page_action *
fyai_page_action_find(const struct fyai_page_action *actions, size_t n,
		      const char *name, size_t len);

/*
 * The view of a tile page for a presentation of the work pane (enum
 * fyai_workpane_present): the whole page, the screen without its head, or
 * the head alone. The value is an enum fytim_page_view.
 */
int fyai_page_view_for(int present);

/* One tile for the pane source: its slot, its cell, and the rows it asks for. */
struct fyai_page_cell {
	unsigned int slot;
	int row, col, row_span, col_span;
	int rows;		/* the rows it asks for, its head included */
	int head_rows;		/* the rows of its head */
	int present;		/* enum fyai_workpane_present */
	bool screen;		/* it holds a surface, whose screen the page draws */
	bool band;		/* it holds text, which the page draws */
};

/*
 * Append the pane as an fy-grid to @out, which may be NULL to size it only.
 * Each tile of @cells stands in its cell of @g: a slot "head:N" as tall as the
 * tallest head of the tiles that start on its row, and under it a slot
 * "tile:N" for the screen in the rows the cell has left. A cell keeps one
 * screen row. A tile shown without its head has no head slot, and its screen
 * starts at the top of the cell. A tile that holds a surface names its screen
 * slot "screen:N" and a tile of text names its slot "text:N", because the page
 * draws them. @sep of @sep_cols columns stands
 * between the
 * columns. The rows are solved as the terminal library solves a pane: a sized
 * row keeps its size, a fitted row takes its tallest tile, and the other rows
 * share what @height leaves in proportion to their tallest tile. A @height of
 * zero or less keeps the rows the tiles ask for. *@rowsp receives the rows of
 * the grid. Returns 0, or -1 for a grid that cannot be written.
 */
int fyai_page_grid(struct fyai_ctx *ctx, const struct fyai_workpane_grid *g,
		   const struct fyai_page_cell *cells, int n, int height,
		   const char *sep, int sep_cols, struct fyai_buf *out,
		   int *rowsp);
/*
 * As fyai_page_grid(), and when @lead is not NULL, column 0 of @g is one cell
 * over every row that holds the slot @lead, as tall as the grid. No tile of
 * @cells stands in column 0 then.
 */
int fyai_page_grid_lead(struct fyai_ctx *ctx,
			const struct fyai_workpane_grid *g,
			const struct fyai_page_cell *cells, int n, int height,
			const char *sep, int sep_cols, const char *lead,
			struct fyai_buf *out, int *rowsp);

struct fyai_page_layout;
/*
 * The side column of @lay in @g: the lead in column 0, then each of the @n
 * tiles in a panel of the tile rows of @lay in column 1, and a row that takes
 * what the panels leave. A zoomed tile takes the whole column.
 */
void fyai_page_side_place(const struct fyai_page_layout *lay, int n,
			  bool zoomed, struct fyai_workpane_grid *g);

/*
 * A layout of a page document: the first entry of its `layouts` that the
 * terminal is large enough for. A band layout keeps the pane in its band; a
 * side layout stands the pane in a column of @pane_cols beside the transcript,
 * each tile a panel of @tile_rows.
 */
struct fyai_page_layout {
	char name[32];
	bool side;
	int pane_cols;
	int tile_rows;
};

/*
 * The layout of the document of @pg for a terminal of @cols by @rows. A side
 * layout needs the fullscreen page, and a document without layouts has one,
 * "band". Returns 0, or -1 for a layout entry that is not valid.
 */
int fyai_page_layout(const struct fyai_page *pg, int cols, int rows,
		     bool fullscreen, struct fyai_page_layout *lay);
/*
 * Call @fn with the name of each layout of the document of @pg, or of the
 * embedded document when @pg is NULL. The name is borrowed for the call.
 * Returns the number of names.
 */
size_t fyai_page_layout_names(const struct fyai_page *pg,
			      void (*fn)(void *arg, const char *name),
			      void *arg);

/*
 * Make the page. Its document is the file of display/page when that file
 * loads, and the embedded data/page.yaml otherwise, with a warning that says
 * why. @actions are the actions a document may name.
 */
struct fyai_page *fyai_page_create(struct fyai_ctx *ctx,
				   const struct fyai_page_action *actions,
				   size_t n);
/*
 * As fyai_page_create(), with the document of the file @path, or the embedded
 * one when @path is NULL or empty. With @strict a file that does not load is
 * an error that says why, and no page is made.
 */
struct fyai_page *fyai_page_create_from(struct fyai_ctx *ctx,
					const char *path, bool strict,
					const struct fyai_page_action *actions,
					size_t n);

/* The display/page setting @pg was made for, or NULL for none. */
const char *fyai_page_document_path(const struct fyai_page *pg);

/*
 * Append a Markdown report of @pg to @md: its document, why a file of
 * display/page is not used, and the state, source and regions of the last
 * frame. Returns 0, or -1.
 */
int fyai_page_report(const struct fyai_page *pg, struct fyai_buf *md);
void fyai_page_destroy(struct fyai_page *pg);
/*
 * The place of the region @id in the last frame: its first row and column
 * into *@rowp and *@colp, and its rows into *@heightp when it is not NULL.
 * False when the last frame had no such region.
 */
bool fyai_page_region(const struct fyai_page *pg, const char *id, int *rowp,
		      int *colp, int *heightp);
/* The surface the page draws on, or NULL before its first frame. */
struct fytim_surface *fyai_page_canvas(const struct fyai_page *pg);

/*
 * Build, render and give the page of this frame to @ft, at @cols by @rows.
 * The renderer is kept while the width stays, and each tile of @st is given
 * its grant. Returns 0, or -1 after it
 * reported the cause.
 */
int fyai_page_publish(struct fyai_page *pg, struct fytim *ft,
		      struct fyai_page_state *st, int cols, int rows);
/* Scroll the named panel. @action is id/up, id/down, id/page-up or id/page-down. */
bool fyai_page_panel_scroll(struct fyai_page *pg, const char *action);

/* Borrowed until the next frame is transcribed. */
const char *fyai_page_panel_focus(struct fyai_page *pg, const char *id);

/*
 * Paint the areas of a review onto the @nrows by @cols @cells of a rendered
 * page: each slot and each marked row of @fr takes the next colour of the
 * palette series as its ground, and its name at its top right. Returns 0, or
 * -1.
 */
int fyai_page_review_paint(const struct fyai_cfg *cfg,
			   struct fytim_cell *cells, int nrows, int cols,
			   const struct fymd_region *fr, size_t count);

/*
 * Render the page of @state at @cols by @rows with its areas painted and
 * named, as SGR text in @picture, and list the areas in @areas, built in @gb:
 * {area, kind, row, col, width, height}. Returns 0, or -1 after it reported
 * the cause.
 */
int fyai_page_review(struct fyai_page *pg, fy_generic state, int cols,
		     int rows, struct fy_generic_builder *gb,
		     struct fyai_buf *picture, fy_generic *areas);

#endif
