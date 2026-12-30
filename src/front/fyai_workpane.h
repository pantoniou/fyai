/*
 * fyai_workpane.h - the one owner of work-pane geometry, focus, and zoom
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYAI_WORKPANE_H
#define FYAI_WORKPANE_H

#include <stdbool.h>

#include "fyai_buf.h"
#include "fyai_ui.h"

struct fyai_ctx;
struct fytim;
struct fytim_surface;
struct fytim_workband;
struct fytim_workpane;
struct fyai_workpane_manager;

/* The one component that writes a pane cap or a tile request. A producer
 * states intent through the operations below and sizes nothing itself. */

enum fyai_workpane_mode {
	FYAI_WORKPANE_NORMAL,
	FYAI_WORKPANE_ZOOMED,
};

/*
 * The pane height policy. FULL is an active disposition, not an absent one:
 * it becomes the layout library's uncapped zero only at the API boundary.
 */
enum fyai_workpane_disposition {
	FYAI_WORKPANE_FULL,
	FYAI_WORKPANE_HALF,
	FYAI_WORKPANE_QUARTER,
	FYAI_WORKPANE_FIXED,
};

/* The most tiles a policy places, and the largest grid it may ask for. */
#define FYAI_WORKPANE_TILES_MAX 32
#define FYAI_WORKPANE_GRID_MAX 16

/* How the pane arranges its tiles. AUTO fits as many equal, readable
 * columns as it can; the rest are arrangements this program states. */
enum fyai_workpane_layout {
	FYAI_WORKPANE_LAYOUT_AUTO,
	FYAI_WORKPANE_LAYOUT_STACK,	/* one screen above another */
	FYAI_WORKPANE_LAYOUT_COLUMNS,	/* a fixed number of columns */
	FYAI_WORKPANE_LAYOUT_MAIN_TOP,	/* one wide screen over the rest */
	FYAI_WORKPANE_LAYOUT_MAIN_LEFT,	/* one tall screen beside the rest */
	FYAI_WORKPANE_LAYOUT_CUSTOM,	/* the policy callback places them */
};

/*
 * Where the pane stands. It is the last band above the prompt by default,
 * which keeps the work next to the transcript it came from. BELOW takes the
 * rows under the prompt instead: the user types over the work, and a pane
 * that grows moves nothing that is being read.
 */
enum fyai_workpane_pos {
	FYAI_WORKPANE_POS_ABOVE,
	FYAI_WORKPANE_POS_BELOW,
};

/*
 * What a tile draws at the size it was given. A screen that cannot be read
 * is worth less than the one line that says whose it is, so a tile too small
 * for its program shows its head and what the program is doing instead.
 */
enum fyai_workpane_present {
	FYAI_WORKPANE_PRESENT_FULL,	/* the screen of the program */
	FYAI_WORKPANE_PRESENT_OUTPUT,	/* the screen, without its head */
	FYAI_WORKPANE_PRESENT_HEAD,	/* the head and an activity mark */
	FYAI_WORKPANE_PRESENT_HIDDEN,	/* the tile was granted nothing */
};

/*
 * The sizes at which a tile changes what it draws. A tile is FULL at or above
 * @full_rows by @full_cols, OUTPUT while it still has @output_rows, and HEAD
 * below that. Zero in a field leaves that step out of the ladder.
 */
struct fyai_workpane_ladder {
	int full_rows, full_cols;
	int output_rows;
};

/* Where a policy put one tile. */
struct fyai_workpane_place {
	int row, col, row_span, col_span;
};

/* The arrangement a policy chose. */
struct fyai_workpane_grid {
	int rows, cols;
	/* 0 shares what the sized tracks leave; FYAI_WORKPANE_TRACK_FIT sizes
	 * the track to its tiles and takes those cells first. */
#define FYAI_WORKPANE_TRACK_FIT (-1)
	int row_size[FYAI_WORKPANE_GRID_MAX];
	int col_size[FYAI_WORKPANE_GRID_MAX];
	struct fyai_workpane_place place[FYAI_WORKPANE_TILES_MAX];
};

/* What a tile holds. The first three tile beside one another as work; a
 * notice is a report to the user and takes a row of its own under them. */
enum fyai_workpane_tile_kind {
	FYAI_WORKPANE_TILE_SHELL,
	FYAI_WORKPANE_TILE_AGENT,
	FYAI_WORKPANE_TILE_BROWSER,
	/* The resume picker. Zoomed, it takes the whole pane. */
	FYAI_WORKPANE_TILE_PICKER,
	FYAI_WORKPANE_TILE_AGENT_VIEW,
	FYAI_WORKPANE_TILE_TEXT,
	FYAI_WORKPANE_TILE_NOTICE,
};

/* True when @kind is work that tiles beside other work. */
static inline bool fyai_workpane_kind_is_work(enum fyai_workpane_tile_kind k)
{
	return k != FYAI_WORKPANE_TILE_NOTICE;
}

/* What a policy is told about one tile, in registration order. */
struct fyai_workpane_tile_info {
	enum fyai_workpane_tile_kind kind;
	int preferred_rows;		/* the height it asks layout for */
	bool focused;
	bool minimized;			/* render only the header */
};

/*
 * A policy places @n tiles. It fills @out with the grid it wants and one
 * placement per tile, and returns 0. A policy that returns non-zero leaves
 * the arrangement to the library.
 */
typedef int (*fyai_workpane_policy_fn)(void *user,
				       const struct fyai_workpane_tile_info *tiles,
				       int n, int term_rows, int term_cols,
				       struct fyai_workpane_grid *out);

/* What the manager asks of the component that owns a tile's program. */
struct fyai_workpane_tile_ops {
	/* Apply a layout grant to the program's grid. The owner may size a
	 * pseudo-terminal and publish; it must not request rows or set a cap. */
	void (*apply_grant)(void *owner, int rows, int cols);
	/* The tile lost keyboard focus, or took it. Chrome only. */
	void (*focus_changed)(void *owner, bool focused);
	/* Draw this much of the program: the tile is too small for the rest. */
	void (*set_presentation)(void *owner, enum fyai_workpane_present p);
	/* Re-render the header after a width change so button regions align. */
	void (*repaint_head)(void *owner);
	/* The last line that the program wrote, for the panel line of a tile
	 * that overflowed, or NULL. The caller frees it. */
	char *(*last_line)(void *owner);
	/* Whether the prompt addresses the owner, whose focused tile then
	 * takes no keys. */
	bool (*addressed)(void *owner);
};

struct fyai_workpane_manager *fyai_workpane_create(struct fyai_ctx *ctx,
						   struct fytim *ft);
void fyai_workpane_destroy(struct fyai_workpane_manager *wm);

/*
 * The pane holding every tile. It is created with the first tile and retired
 * with the last, so a session that runs no program shows no pane.
 */
struct fytim_workpane *fyai_workpane_acquire(struct fyai_workpane_manager *wm);
struct fyai_buf;
struct fyai_page_layout;
/*
 * Append the pane as an fy-grid of tile slots to @out (NULL to size it only):
 * the tiles in the cells the layout gives them, the zoomed tile alone, at
 * @height rows or, for zero, the rows the tiles ask for within the pane
 * ceiling. With a side @lay the tiles stand in a column of its pane columns,
 * each a panel of its tile rows, beside a cell that holds the slot @lead.
 * *@rowsp receives the rows. Returns 0, or non-zero with no tile.
 *
 * At a positive @height the grid never takes more rows: a tile that cannot
 * have its head and a row of content overflows, the oldest tile without the
 * focus first, and stands outside the grid until a later grid has room.
 */
int fyai_workpane_page_grid(struct fyai_workpane_manager *wm, int height,
			    const char *sep, int sep_cols,
			    const struct fyai_page_layout *lay,
			    const char *lead,
			    struct fyai_buf *out, int *rowsp);
/* Keep what the panel line of the tile of @sf says: the first line of the
 * UI Markdown @title and the state @mark. */
int fyai_workpane_tile_set_summary(struct fyai_workpane_manager *wm,
				   const struct fytim_surface *sf,
				   const char *title, enum fyai_ui_mark mark);
/* The rows that display/work_zoom_rows gives the work on a terminal of
 * @rows rows. */
int fyai_workpane_ceiling(const struct fyai_workpane_manager *wm, int rows);
/* List the tile of @sf with the agents, whatever its kind. */
void fyai_workpane_tile_set_agent(struct fyai_workpane_manager *wm,
				  const struct fytim_surface *sf, bool agent);
/*
 * The UI Markdown of the work in the live panel: a list with one line for
 * each piece of work that has no room, cut to the @cols columns of the page.
 * A line starts in the gutter with the UI Markdown of its state in @marks,
 * which the theme makes and which takes @mark_cols columns; @blank is an
 * empty gutter. With @max above zero, at most @max lines, the last of which
 * counts those left out.
 */
struct fyai_panel_list {
	struct fyai_buf out;
	const char *const *marks;	/* by enum fyai_ui_mark */
	const char *blank;
	int mark_cols, cols, max, count, shown;
	bool blinks;		/* a piece of the work runs */
};

void fyai_panel_list_init(struct fyai_panel_list *pl,
			  const char *const *marks, int mark_cols,
			  const char *blank, int cols, int max);
/* Add a line: the state @mark, the UI Markdown @title (its first line) and
 * the plain text @last, which may be NULL; @last is changed. */
int fyai_panel_list_add(struct fyai_panel_list *pl, enum fyai_ui_mark mark,
			const char *title, char *last);
/* The source of the list, which the caller frees, or NULL with no line. */
char *fyai_panel_list_finish(struct fyai_panel_list *pl);
/* Add a line for each tile that overflowed: of agents (@agents) or of the
 * other work. */
int fyai_workpane_panel_add(const struct fyai_workpane_manager *wm,
			    bool agents, struct fyai_panel_list *pl);
/* The rows that the page can give the pane at most, for the sizing of
 * fyai_workpane_page_grid() at height zero; 0 for the pane ceiling only. */
void fyai_workpane_set_room(struct fyai_workpane_manager *wm, int rows);
/* The page gave the pane no rows: every tile overflows. */
void fyai_workpane_overflow_all(struct fyai_workpane_manager *wm);

/* The pane while a tile holds it, or NULL. Borrowed. */
struct fytim_workpane *fyai_workpane_pane(const struct fyai_workpane_manager *wm);
void fyai_workpane_release(struct fyai_workpane_manager *wm);
/* Apply grid and chrome configuration to an existing pane. */
void fyai_workpane_configure(struct fyai_workpane_manager *wm);

/*
 * Register a live tile. @preferred_rows is the height the tile asks layout
 * for, independent of what it has drawn; negative prefers the whole pane,
 * zero leaves the request to the library. @max_rows is a tile policy; zero
 * lifts it.
 */
int fyai_workpane_register(struct fyai_workpane_manager *wm,
			   struct fytim_surface *sf,
			   enum fyai_workpane_tile_kind kind, void *owner,
			   const struct fyai_workpane_tile_ops *ops,
			   int preferred_rows, int max_rows);
/* Register a band tile, which the manager sizes only through the pane. */
int fyai_workpane_register_band(struct fyai_workpane_manager *wm,
				struct fytim_workband *band,
				enum fyai_workpane_tile_kind kind, void *owner);
/*
 * Set the owner of a band tile. Only repaint_head of @ops is called, when the
 * granted width of the band changes.
 */
void fyai_workpane_band_set_ops(struct fyai_workpane_manager *wm,
				struct fytim_workband *band,
				const struct fyai_workpane_tile_ops *ops,
				void *owner);
/* Retire a tile. Focus and zoom that named it are cleared in the same pass. */
void fyai_workpane_unregister(struct fyai_workpane_manager *wm,
			      struct fytim_surface *sf);
/*
 * Give back the slot of the newest tile when it never showed anything: a
 * probe that measured a grant must not take the number of the tile after it.
 */
void fyai_workpane_slot_return(struct fyai_workpane_manager *wm,
			       struct fytim_surface *sf);
void fyai_workpane_unregister_band(struct fyai_workpane_manager *wm,
				   struct fytim_workband *band);

/* The component that owns @sf, or NULL. */
void *fyai_workpane_tile_owner(const struct fyai_workpane_manager *wm,
			       const struct fytim_surface *sf,
			       enum fyai_workpane_tile_kind *kindp);

/*
 * The owner of @sf if the tile was registered with @ops, else NULL. Use this to
 * get the type of the owner: tiles of one kind can have owners of many types.
 */
void *fyai_workpane_tile_owner_of(const struct fyai_workpane_manager *wm,
				  const struct fytim_surface *sf,
				  const struct fyai_workpane_tile_ops *ops);

/*
 * Where the bytes of the focused tile go: one router serves every tile, set
 * once by the component that owns the programs. Give @len bytes to the tile
 * that holds the keys, as if the user had typed them at it. Returns false
 * when the keys are the prompt's, so a caller can act on them itself. It is
 * how a key the terminal of this process took for itself - ^C, which arrives
 * as a signal - reaches the program it was meant for.
 */
bool fyai_workpane_keys_deliver(struct fyai_workpane_manager *wm,
				const char *data, size_t len);
void fyai_workpane_set_keys_router(struct fyai_workpane_manager *wm,
				   fyai_ui_keys_fn cb, void *user);

/* Prefer the whole pane, as a user-owned program does. */
#define FYAI_WORKPANE_FILL (-1)

/* Choose the arrangement. @columns applies to FYAI_WORKPANE_LAYOUT_COLUMNS. */
void fyai_workpane_set_layout(struct fyai_workpane_manager *wm,
			      enum fyai_workpane_layout layout, int columns);
enum fyai_workpane_layout
fyai_workpane_layout(const struct fyai_workpane_manager *wm);
/* Choose where the pane stands against the prompt. */
void fyai_workpane_set_position(struct fyai_workpane_manager *wm,
				enum fyai_workpane_pos pos);
enum fyai_workpane_pos
fyai_workpane_position(const struct fyai_workpane_manager *wm);
/* Place the tiles with @fn. Selecting CUSTOM without one falls back to AUTO. */
void fyai_workpane_set_policy(struct fyai_workpane_manager *wm,
			      fyai_workpane_policy_fn fn, void *user);
/* The sizes at which @sf changes what it draws. */
void fyai_workpane_tile_set_ladder(struct fyai_workpane_manager *wm,
				   struct fytim_surface *sf,
				   const struct fyai_workpane_ladder *ladder);
/*
 * Solve the arrangement for @n tiles described by @info, which is the tiles
 * the manager holds when @info is NULL. Returns 0 and fills @out, or non-zero
 * when the layout leaves the arrangement to the library.
 */
int fyai_workpane_place(struct fyai_workpane_manager *wm,
			const struct fyai_workpane_tile_info *info, int n,
			struct fyai_workpane_grid *out);

/* What @sf would draw if it were granted @rows by @cols. */
enum fyai_workpane_present
fyai_workpane_present_at(const struct fyai_workpane_manager *wm,
			 const struct fytim_surface *sf, int rows, int cols);

/* What @sf was last told to draw. */
enum fyai_workpane_present
fyai_workpane_tile_presentation(const struct fyai_workpane_manager *wm,
				const struct fytim_surface *sf);

/* Say whether @sf may still take focus. A program that ended may not. */
void fyai_workpane_tile_set_selectable(struct fyai_workpane_manager *wm,
				       struct fytim_surface *sf, bool ok);

struct markdown_region;

/*
 * The clickable regions of the head of @sf, from the first cell of its head
 * text. The manager owns @regions from here and frees them with the tile or
 * with the next call. A tile that is not registered frees them at once.
 */
void fyai_workpane_tile_set_regions(struct fyai_workpane_manager *wm,
				    struct fytim_surface *sf,
				    struct markdown_region *regions,
				    size_t count);
/* The id of the head region of @sf at @row and @col, or NULL. Valid until
 * the regions of the tile change. */
const char *fyai_workpane_tile_region_at(const struct fyai_workpane_manager *wm,
					 const struct fytim_surface *sf,
					 size_t row, int col);
struct fyai_page_tile;

/* Keep a copy of @rows, the rendered head of @sf, for a page to draw. NULL
 * or an empty head removes it. Returns 0, or -1 after it reported the cause. */
int fyai_workpane_tile_set_head(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, const char *rows);
/*
 * The tiles of the pane that hold a surface, at most @max, in the order of the
 * pane, for a page to draw. The head, the acts and the margin are borrowed and
 * valid until the tile changes. Returns the count.
 */
int fyai_workpane_page_tiles(const struct fyai_workpane_manager *wm,
			     struct fyai_page_tile *tiles, int max);
/*
 * Scroll the tile of text in the page slot @slot by @delta rows toward the
 * start of its content, or by @delta pages. It stays on the rows it shows
 * while the content grows, until it is back at the end. Returns false when
 * @slot is not a tile of text.
 */
bool fyai_workpane_band_scroll(struct fyai_workpane_manager *wm,
			       unsigned int slot, int delta, bool pages);
/* Return every tile of text to the end of its content. */
void fyai_workpane_bands_follow(struct fyai_workpane_manager *wm);
/* Record what the page gave the screen of @sf in its last frame. */
void fyai_workpane_tile_set_page_grant(struct fyai_workpane_manager *wm,
				       const struct fytim_surface *sf,
				       int rows, int cols);
/* What the last page gave the screen of @sf; false when no page gave it any. */
bool fyai_workpane_tile_page_grant(const struct fyai_workpane_manager *wm,
				   const struct fytim_surface *sf, int *rows,
				   int *cols);
/* The same for a tile of text: what the page gave @band. */
void fyai_workpane_band_set_page_grant(struct fyai_workpane_manager *wm,
				       const struct fytim_workband *band,
				       int rows, int cols);
bool fyai_workpane_band_page_grant(const struct fyai_workpane_manager *wm,
				   const struct fytim_workband *band, int *rows,
				   int *cols);
/* The page slot of the tile of @sf into *@slotp; false for no such tile. */
bool fyai_workpane_surface_slot(const struct fyai_workpane_manager *wm,
				const struct fytim_surface *sf,
				unsigned int *slotp);
/* The surface of the tile in the page slot "tile:@slot", or NULL. */
struct fytim_surface *
fyai_workpane_slot_surface(const struct fyai_workpane_manager *wm,
			   unsigned int slot);

/*
 * The Markdown of the cap row of the pane into @buf: its height, its tiles,
 * how many are shown and how many the layout hid, and the keys that move
 * between them. Returns the length, as snprintf() does.
 */
int fyai_workpane_cap_source(const struct fyai_workpane_manager *wm,
			     char *buf, size_t size);

/* Keyboard focus. Focus never changes pane or tile geometry. */
void fyai_workpane_set_focus(struct fyai_workpane_manager *wm,
			     struct fytim_surface *sf);
void fyai_workpane_clear_focus(struct fyai_workpane_manager *wm);
/*
 * Hide or show the pane. Hiding preserves its tiles and programs, renders
 * nothing, and clears keyboard focus. Focusing a tile shows the pane.
 */
void fyai_workpane_set_hidden(struct fyai_workpane_manager *wm, bool hidden);
bool fyai_workpane_hidden(const struct fyai_workpane_manager *wm);

/*
 * Minimize @sf to a header row below the screens, or restore it. A minimized
 * tile cannot be focused or zoomed, and its program retains its current size.
 * Return -1 if @sf is not registered with the pane.
 */
int fyai_workpane_set_minimized(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, bool minimized);
bool fyai_workpane_minimized(const struct fyai_workpane_manager *wm,
			     const struct fytim_surface *sf);

/* Focus the next live tile in screen order, then the prompt. */
bool fyai_workpane_focus_next(struct fyai_workpane_manager *wm);
/* Write at most @max focusable tiles to @out in row-major screen order.
 * Exclude hidden tiles; include only the zoomed tile when zoom is active.
 * Return the number of entries written. */
int fyai_workpane_screen_order(struct fyai_workpane_manager *wm,
			       struct fytim_surface **out, int max);
struct fytim_surface *
fyai_workpane_focused(const struct fyai_workpane_manager *wm);

/* Zoom. Zoom selects the only visible tile and preserves focus. */
int fyai_workpane_set_zoom(struct fyai_workpane_manager *wm,
			   struct fytim_surface *sf);
void fyai_workpane_clear_zoom(struct fyai_workpane_manager *wm);
struct fytim_surface *
fyai_workpane_zoomed(const struct fyai_workpane_manager *wm);

/* The terminal changed size. Fractional dispositions follow it. */
void fyai_workpane_terminal_resize(struct fyai_workpane_manager *wm, int rows,
				   int cols);
/* Set the pane height policy. @fixed_rows applies to FYAI_WORKPANE_FIXED. */
void fyai_workpane_set_disposition(struct fyai_workpane_manager *wm,
				   enum fyai_workpane_disposition d,
				   int fixed_rows);
enum fyai_workpane_disposition
fyai_workpane_disposition(const struct fyai_workpane_manager *wm);
/* The row cap the last reconciliation resolved; zero is uncapped. */
int fyai_workpane_resolved_rows(const struct fyai_workpane_manager *wm);
/* The height @sf asks layout for, which its content never changes. */
int fyai_workpane_tile_preferred_rows(const struct fyai_workpane_manager *wm,
				      const struct fytim_surface *sf);

/* Adopt the disposition the configuration states. */
void fyai_workpane_adopt_config(struct fyai_workpane_manager *wm);
/* Advance the pane height policy and report it. */
void fyai_workpane_cycle_disposition(struct fyai_workpane_manager *wm);

/* Bring the library's state to the manager's. Idempotent and not reentrant. */
void fyai_workpane_reconcile(struct fyai_workpane_manager *wm);
/* Read grants after a layout pass and hand them to tile owners. */
void fyai_workpane_layout_complete(struct fyai_workpane_manager *wm);
/* Record the grid a program acknowledged. Layout intent is unchanged. */
void fyai_workpane_grid_resized(struct fyai_workpane_manager *wm,
				struct fytim_surface *sf, int rows, int cols);

/* True when the configured tile controls need the mouse. */
bool fyai_workpane_wants_mouse(const struct fyai_ctx *ctx);

#endif
