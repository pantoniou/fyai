/* SPDX-License-Identifier: MIT */
/*
 * fyai_transcript_view.h - the transcript of a fullscreen page.
 *
 * A fullscreen page has no scrollback of the terminal: the transcript is a
 * view the program draws into the "transcript" region of its page. The view
 * holds rendered rows - the stored conversation, rendered through the one
 * presentation path at the width of the region one exchange at a time, and
 * the rows of the turn in flight - and the window of them that the region
 * shows.
 */
#ifndef FYAI_TRANSCRIPT_VIEW_H
#define FYAI_TRANSCRIPT_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <libfyaml.h>

struct fyai_ctx;
struct fyai_transcript_view;

struct fyai_transcript_view *fyai_transcript_view_create(void);
void fyai_transcript_view_destroy(struct fyai_transcript_view *v);

/*
 * Replace the stored rows with the rendered @text of @len bytes, one row for
 * each line, as one exchange. The live rows are left as they are. Returns 0,
 * or -1 when memory runs out.
 */
int fyai_transcript_view_set_stored(struct fyai_transcript_view *v,
				    const char *text, size_t len);

/*
 * Render exchange @index at @width columns: an allocated *@textp of *@lenp
 * bytes, one row for each line. Returns 0, or -1.
 */
typedef int (*fyai_transcript_view_render_fn)(void *user, size_t index,
					      int width, char **textp,
					      size_t *lenp);

/* The rows exchange @index takes at @width columns, without rendering it. */
typedef size_t (*fyai_transcript_view_measure_fn)(void *user, size_t index,
						  int width);

/*
 * Make the stored rows the exchanges @keys at @width columns, for a region of
 * @height rows. An exchange whose key and width did not change keeps its rows
 * or its measure. Any other is measured with @measure, and only the exchanges
 * the region shows are rendered with @render; without @measure every exchange
 * is rendered. A view scrolled back keeps the row at its top: the exchange
 * that holds it and the row in that exchange. Returns 0, or -1 when an
 * exchange does not render, which leaves the view as it was.
 */
int fyai_transcript_view_update(struct fyai_transcript_view *v, int width,
				int height, const uintptr_t *keys,
				size_t count,
				fyai_transcript_view_render_fn render,
				fyai_transcript_view_measure_fn measure,
				void *user);

/* Whether a region of @height rows shows an exchange that is only measured. */
bool fyai_transcript_view_needs_render(const struct fyai_transcript_view *v,
				       int height);

/*
 * Append the rendered @text of @len bytes to the live rows. A row that the
 * last append did not end with a newline continues. Returns 0, or -1.
 */
int fyai_transcript_view_append_live(struct fyai_transcript_view *v,
				     const char *text, size_t len);

/* The live row that the next append starts, or SIZE_MAX when it continues
 * a row. */
size_t fyai_transcript_view_live_mark(const struct fyai_transcript_view *v);

/*
 * The live rows from @mark were made from the Markdown @md at @width, with
 * the blank rows at the end dropped when @trim. A change of width makes them
 * again. Rows that do not end, or that another source holds, keep no source.
 * The view keeps a copy of @md. Returns 0, or -1.
 */
int fyai_transcript_view_source_live(struct fyai_transcript_view *v,
				     size_t mark, const char *md, int width,
				     bool trim);
/* The live rows that a source makes again. */
size_t fyai_transcript_view_live_sourced(const struct fyai_transcript_view *v);

/* Drop the live rows, as when the turn they belong to is stored. */
void fyai_transcript_view_clear_live(struct fyai_transcript_view *v);

/*
 * Drop the live rows after an update that stored their turn, and render what
 * a region of @height rows then shows. The update chose what to render with
 * the live rows at the end of the view; without them the view shows the new
 * exchange, which was only measured. The arguments are those of
 * fyai_transcript_view_update(). Returns 0, or -1 as it does.
 */
int fyai_transcript_view_replace_live(struct fyai_transcript_view *v,
				      int width, int height,
				      const uintptr_t *keys, size_t count,
				      fyai_transcript_view_render_fn render,
				      fyai_transcript_view_measure_fn measure,
				      void *user);

/*
 * The live rows so far are the card of the line the user typed, which opens a
 * turn. A later exchange that holds the line makes the card again and takes
 * these rows out.
 */
void fyai_transcript_view_echo_mark(struct fyai_transcript_view *v);

/* Replace the rendered rows of the in-flight tail. The view owns a copy. The
 * tail has no final rows until fyai_transcript_view_set_tail_final(). */
int fyai_transcript_view_set_tail(struct fyai_transcript_view *v,
				  const char *text, size_t len);

/*
 * The first @rows rows of the tail no longer change: the renderer froze them.
 * They count as final rows when nothing stands before them that can change.
 */
void fyai_transcript_view_set_tail_final(struct fyai_transcript_view *v,
					 size_t rows);

/*
 * Replace the rendered rows of the live block of @key, which a call in flight
 * owns, and open it after the other blocks when it is not open. Blocks stand
 * after the live rows and before the tail. The view owns a copy. Returns 0,
 * or -1.
 */
int fyai_transcript_view_block_set(struct fyai_transcript_view *v,
				   uintptr_t key, const char *text, size_t len);

/* Drop the live block of @key, as when its call commits its rows. */
void fyai_transcript_view_block_drop(struct fyai_transcript_view *v,
				     uintptr_t key);

/*
 * Scroll a region of @height rows so that it shows the live block of @key, or
 * its last rows when it is taller than the region. A block already shown
 * moves nothing.
 */
void fyai_transcript_view_show_block(struct fyai_transcript_view *v,
				     uintptr_t key, int height);

/*
 * The row of the first row of the live block of @key in a region of @height
 * rows, from its top, into *@rowp: negative above the region and @height or
 * more under it. False when the block is not open.
 */
bool fyai_transcript_view_block_top(struct fyai_transcript_view *v,
				    uintptr_t key, int height, int *rowp);

/* The place of the live block of @key among the blocks, from 0 in the order
 * they opened, or -1 when it is not open. */
int fyai_transcript_view_block_index(const struct fyai_transcript_view *v,
				     uintptr_t key);

/* Whether the live block of @key is open. */
bool fyai_transcript_view_has_block(const struct fyai_transcript_view *v,
				    uintptr_t key);

/* The rows the view holds: stored, committed live rows, live blocks, then the
 * tail. */
size_t fyai_transcript_view_rows(const struct fyai_transcript_view *v);

/*
 * The rows from the first that no longer change: the stored exchanges, the
 * presented rows and the frozen rows of the tail, without the live blocks and
 * the mutable rows of the tail.
 */
size_t fyai_transcript_view_final_rows(const struct fyai_transcript_view *v);

/*
 * The mark of the rows that the owner took out of the view, from the first.
 * A render of the stored exchanges moves it with the rows it stands in, and
 * the stored rows that replace the live rows take it to their end.
 */
size_t fyai_transcript_view_sent(const struct fyai_transcript_view *v);
void fyai_transcript_view_set_sent(struct fyai_transcript_view *v, size_t rows);

/* The text of row @index, borrowed until the view changes; "" for a row of an
 * exchange that is only measured, or past the end. */
const char *fyai_transcript_view_row(const struct fyai_transcript_view *v,
				     size_t index);

/*
 * Scroll the view by @delta rows for a region of @height rows: back through
 * the transcript when positive, toward its end when negative. The view stops
 * at either end. A view at the end follows the rows that arrive; a view
 * scrolled back keeps its top row.
 */
void fyai_transcript_view_scroll(struct fyai_transcript_view *v, int delta,
				 int height);

/* Whether the view is at the end of the transcript. */
bool fyai_transcript_view_at_end(const struct fyai_transcript_view *v);

/*
 * The rows a region of @height rows shows, from its top, and their count in
 * *@countp. The rows are borrowed until the view changes.
 */
const char *const *fyai_transcript_view_window(struct fyai_transcript_view *v,
					       int height, int *countp);

/*
 * The text of a selection over the rows a region of @height rows shows, from
 * the cell @row0, @col0 to the cell @row1, @col1 in reading order, as the
 * rows are read: without their styles and links, and without the blanks that
 * end a row. Returns an allocated string, or NULL when memory runs out.
 */
char *fyai_transcript_view_copy(struct fyai_transcript_view *v, int height,
				int row0, int col0, int row1, int col1);

/* The kind of block that a marked row of the view begins. */
enum fyai_view_mark_kind {
	FYAI_VIEW_MARK_NONE,
	FYAI_VIEW_MARK_FENCE,	/* a fenced block of the Markdown */
	FYAI_VIEW_MARK_CALL,	/* the title row of a tool call */
};

struct fyai_view_mark {
	enum fyai_view_mark_kind kind;
	char *arg;	/* the language of a fence, or the id of a call */
	char *text;	/* a fence: its code, as the rows show it; else NULL */
};

/*
 * Return true when row @row of a region of @height rows begins a marked
 * block, and fill @mark with the kind. Only stored exchanges have marks. The
 * caller releases @mark with fyai_view_mark_release().
 */
bool fyai_transcript_view_mark_at(struct fyai_transcript_view *v, int height,
				  int row, struct fyai_view_mark *mark);
void fyai_view_mark_release(struct fyai_view_mark *mark);

/*
 * Forget the rows of every exchange, for a change that the width does not
 * say, such as the measured width of a glyph: the next refresh makes them
 * again.
 */
void fyai_transcript_view_invalidate(struct fyai_transcript_view *v);

/*
 * Bring the stored rows up to the conversation of @ctx at @width columns, for
 * a region of @height rows: an exchange that was stored since, or that
 * changed, is measured, and the exchanges the region shows are rendered; the
 * others keep their rows. The live rows go when the head of the conversation
 * changed. Returns 0, or -1 with the cause reported.
 */
int fyai_transcript_view_refresh(struct fyai_ctx *ctx,
				 struct fyai_transcript_view *v, int width,
				 int height);

#endif
