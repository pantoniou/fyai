/* SPDX-License-Identifier: MIT */
#ifndef FYAI_UI_H
#define FYAI_UI_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "fyai_diag.h"

struct fyai_ctx;
struct fyai_cfg;
struct fyai_buf;
struct markdown_update;
struct fytim_workband;
struct fytim_surface;
struct fyai_tool_meter;
struct fyai_terminal_view;

/* Bytes the user typed for the surface holding the keys. */
typedef void (*fyai_ui_keys_fn)(void *user, const char *data, size_t len);

int fyai_ui_open(struct fyai_ctx *ctx);
void fyai_ui_close(struct fyai_ctx *ctx);
/* Name a point of the recording that --cast asks for; no effect without it. */
void fyai_ui_marker(struct fyai_ctx *ctx, const char *label);
/*
 * The recording of the screen that /cast and the key fyai.cast.toggle start and
 * stop. fyai_ui_cast_path() is the file while it records, NULL otherwise.
 * fyai_ui_cast_start() records to the next free name of @file, or of
 * display/record_file when @file is NULL. Both give the file in *@pathp, which
 * the caller frees. They report a failure and return -1.
 */
const char *fyai_ui_cast_path(const struct fyai_ctx *ctx);
int fyai_ui_cast_start(struct fyai_ctx *ctx, const char *file, char **pathp);
int fyai_ui_cast_stop(struct fyai_ctx *ctx, char **pathp);

/*
 * Say if a user types here. A sub-agent draws on a terminal that only the
 * parent reads. It therefore asks for no prompt, and the rows go to its work.
 */
void fyai_ui_prompt_enabled(struct fyai_ctx *ctx, bool enabled);
/* A configured colour as 0xRRGGBB, with or without a leading hash. */
bool fyai_ui_color_parse(const char *text, uint32_t *out);
/* That, or `reverse` for the ground the terminal draws text in. */
bool fyai_ui_ground_parse(const char *text, uint32_t *out);
/* Reassert runtime values owned by an active terminal UI. */
void fyai_ui_config_reassert(struct fyai_ctx *ctx);
/* Re-read the display configuration a live session holds. */
void fyai_ui_config_changed(struct fyai_ctx *ctx);
bool fyai_ui_active(const struct fyai_ctx *ctx);

/*
 * Request a clipboard PNG from the terminal via OSC 5522 for the next message.
 * Return true if the request starts; the UI then attaches the reply or falls
 * back to fyai_media_attach_clipboard() on failure or timeout. Return false
 * when no UI is active, media/terminal_clipboard disables terminal reads, or
 * another request is already in flight so the caller can invoke local helpers
 * synchronously.
 */
bool fyai_ui_clipboard_image(struct fyai_ctx *ctx, const char *name);

/* Whether the terminal takes 24-bit colour. True without a display. */
bool fyai_ui_truecolor(const struct fyai_ctx *ctx);
char *fyai_ui_readline(struct fyai_ctx *ctx);
char *fyai_ui_take_line(struct fyai_ctx *ctx);
/* The head of the input queue. The line stays queued. */
const char *fyai_ui_peek_line(struct fyai_ctx *ctx);
/* The line @n places behind the head of the queue, or NULL. */
const char *fyai_ui_peek_line_nth(struct fyai_ctx *ctx, size_t n);
/* Take the line at position @n of the input queue out of it, or NULL. */
char *fyai_ui_take_line_nth(struct fyai_ctx *ctx, size_t n);
/* Whether the input queue holds an unprocessed line. */
bool fyai_ui_has_line(struct fyai_ctx *ctx);
/* End the session at the next pass, as an end of input does. */
void fyai_ui_quit_request(struct fyai_ctx *ctx);
bool fyai_ui_quit_requested(const struct fyai_ctx *ctx);
void fyai_ui_drain_output(struct fyai_ctx *ctx);
/* The rows drawn so far are the card of the line that opens a turn. */
void fyai_ui_echo_mark(struct fyai_ctx *ctx);
/*
 * Present again the status and the diagnostics that the error spool showed
 * while no turn ran, after stored turns replaced the live rows that held
 * them: a client that receives the turns of its worker calls it after each
 * sync, with @wiped set when the sync replaced the live rows. What is
 * held stays held, so a second sync shows it again; it is not presented twice
 * on the rows it already stands on. A turn that starts forgets it: it stood
 * before the turn.
 */
void fyai_ui_held_replay(struct fyai_ctx *ctx, bool wiped);
/*
 * Add @text to what fyai_ui_held_replay() presents: output that no stored
 * turn will hold, such as that of a command whose record went to the branch
 * the session left.
 */
void fyai_ui_held_add(struct fyai_ctx *ctx, const char *text, size_t len);
/* Forget what fyai_ui_held_replay() holds: a turn is about to start. */
void fyai_ui_held_drop(struct fyai_ctx *ctx);
void fyai_ui_history_load(struct fyai_ctx *ctx, const char *path);
void fyai_ui_history_save(struct fyai_ctx *ctx, const char *path,
			  const char *line);
/* Return the display terminal descriptor, or -1. */
int fyai_ui_tty_fd(const struct fyai_ctx *ctx);
/* Schedule a frame after a terminal resize. */
void fyai_ui_resized(struct fyai_ctx *ctx);
int fyai_ui_commit(struct fyai_ctx *ctx, const char *buf, size_t len);
/*
 * Whether the terminal draws kitty graphics, with the pixels of a cell (0 when
 * unknown) in @cell_w and @cell_h. A view that renders for the UI can ask too.
 */
bool fyai_ui_gfx(const struct fyai_ctx *ctx, unsigned int *cell_w,
		 unsigned int *cell_h);
/* Write @buf to the terminal now, ahead of the rows that follow. */
int fyai_ui_gfx_emit(struct fyai_ctx *ctx, const char *buf, size_t len);
/*
 * Present @buf as the continuation of the current unit, or keep it for the
 * pane that captures. It adds no separation and records no flow: the sink
 * does both.
 */
int fyai_ui_present(struct fyai_ctx *ctx, const char *buf, size_t len);
/* The same, for the rows that @md rendered to: a change of width renders @md
 * again. */
int fyai_ui_present_markdown(struct fyai_ctx *ctx, const char *buf,
			     size_t len, const char *md);
int fyai_ui_tail_apply(struct fyai_ctx *ctx, const struct markdown_update *upd);
/* Discard rendered stream rows before a full-width rerender. */
void fyai_ui_tail_reflow_reset(struct fyai_ctx *ctx);
/* Present the rows of the tail that ends: the frozen rows and the healed
 * render @buf of @len bytes. @md is the source of both, or NULL. */
void fyai_ui_tail_finish(struct fyai_ctx *ctx, const char *buf, size_t len,
			 const char *md);
void fyai_ui_set_busy(struct fyai_ctx *ctx, bool busy);
bool fyai_ui_busy(const struct fyai_ctx *ctx);
void fyai_ui_repaint(struct fyai_ctx *ctx);
/* The caller owns the draft copy. Editing remains in the terminal library. */
/* A line for who the prompt addresses, or with NULL an interrupt. */
typedef void (*fyai_ui_target_fn)(void *data, const char *line);
/*
 * Let the prompt address @name: the lines and the interrupts of the user go
 * to @fn, and the line that the user was typing waits until the prompt is
 * the user's own again, which a NULL @name makes it.
 */
int fyai_ui_prompt_target(struct fyai_ctx *ctx, const char *name,
			  fyai_ui_target_fn fn, void *data);
char *fyai_ui_input_copy(struct fyai_ctx *ctx);
void fyai_ui_input_set(struct fyai_ctx *ctx, const char *text);

/* Whether a question can be put to the user: the page renderer draws it, or,
 * in a process with no display, a remote consumer of the UI model shows it. */
bool fyai_ui_ask_available(struct fyai_ctx *ctx);

/*
 * Report the page of the live screen as a notice: its document, and the
 * state, source and regions of the last frame.
 */
int fyai_ui_page_report(struct fyai_ctx *ctx);
/*
 * Turn the review of the live page "on" or "off", or over when @how is NULL:
 * each area of the screen takes a colour and its name. *@on says the result.
 * Returns 0, or -1 when the page renderer does not draw the screen.
 */
int fyai_ui_page_review(struct fyai_ctx *ctx, const char *how, bool *on);
/*
 * Solve the layout of the page now, as the next frame would, without
 * painting: a tile registered since then has its grant after it. Returns
 * false when the page renderer does not draw the screen.
 */
bool fyai_ui_layout_now(struct fyai_ctx *ctx);
/* The layout of the page of the last frame, or "" without a page. */
const char *fyai_ui_page_layout(struct fyai_ctx *ctx);
/* The page of the session, or NULL. Borrowed. */
struct fyai_page;
const struct fyai_page *fyai_ui_page(struct fyai_ctx *ctx);
/* The actions of the page of the session, which a page document may name. */
struct fyai_page_action;
void fyai_ui_page_actions(const struct fyai_page_action **actions, size_t *n);
/* An interrupt reached the session (Escape, or SIGINT from ^C). Discards a
 * half-typed line on an idle prompt, ends the session when there is nothing to
 * discard, and cancels the turn while busy. */
/*
 * Act on an interrupt. Returns true when it was given to the program that
 * holds the keys, which is what a ^C typed into a tile is: the turn of this
 * process is not what the user was interrupting.
 */
bool fyai_ui_interrupt(struct fyai_ctx *ctx);

void fyai_ui_signal(struct fyai_ctx *ctx, int signo);
/*
 * Set the header and the status of the input area. @top and @bottom_row are
 * the pre-rendered header and status rows; @top_source and @bottom are their
 * palette-colored, escaped Markdown sources for pages rendered as UI
 * Markdown.
 */
void fyai_ui_update_banner(struct fyai_ctx *ctx, const char *top,
			   const char *top_source,
			   const char *bottom, const char *bottom_row);
/* Present the header and the status from the session store of the UI model. */
void fyai_ui_header_refresh(struct fyai_ctx *ctx);
/* Columns the header may fill: the frame width less the scrolled hint. 0 when
 * the width is not known. */
int fyai_ui_header_room(struct fyai_ctx *ctx);
int fyai_ui_update_prompt_style(struct fyai_ctx *ctx);
int fyai_ui_external_begin(struct fyai_ctx *ctx);
int fyai_ui_external_end(struct fyai_ctx *ctx);
/* Create an independent text tile in the work pane. */
/*
 * Whether the live output of a shell or agent call goes into the transcript at
 * the position of the call: display/tool_display is inline.
 */
bool fyai_ui_tools_inline(const struct fyai_ctx *ctx);
/*
 * Render a band into the transcript block of @key, as
 * fyai_ui_shell_workband_update() renders a tile when @command is set, else
 * as fyai_ui_workband_update(). @commit drops the block and presents the
 * whole band in the transcript. Returns 0, or -1.
 */
int fyai_ui_inline_update(struct fyai_ctx *ctx, uintptr_t key, bool commit,
			  const char *title, const char *command,
			  const char *body, size_t len,
			  const char *first_margin);
/*
 * Draw the @screen of a terminal session, @len bytes of rows that already
 * carry the indent of tool output, in the transcript block of @key under the
 * head of a call, with the @command row of a shell call when it is not NULL:
 * the last @rows rows of it, with frame @frame of the mark of a call that
 * runs. @done presents the whole of it in the transcript with the mark
 * of the outcome @ok, and drops the block. @agent lists a block that has no
 * room with the agents, else with the shells. Returns 0, or -1.
 */
int fyai_ui_inline_terminal(struct fyai_ctx *ctx, uintptr_t key,
			    const char *title, const char *command,
			    const char *screen, size_t len, int rows,
			    size_t frame, bool done, bool ok, bool agent);
/*
 * Give the keys to the transcript block of @key, which has no surface: the
 * canvas of the page takes them, @cb gets what is typed, and a fullscreen
 * view scrolls to the block. A @key of 0 gives the keys back to the prompt.
 * Returns 0, or -1 when the block is not shown.
 */
int fyai_ui_inline_keys(struct fyai_ctx *ctx, uintptr_t key,
			fyai_ui_keys_fn cb, void *user);
/* The place of the transcript block of @key in the transcript, from 0, or -1
 * when it is not shown. */
int fyai_ui_inline_index(struct fyai_ctx *ctx, uintptr_t key);
/*
 * The place on the screen, in the last frame, of the first row of the
 * transcript block of @key, or of the tile @sf: row and column into *@rowp
 * and *@colp. A block scrolled out of the view has a row outside it. False
 * when the page has no such place.
 */
bool fyai_ui_inline_pos(struct fyai_ctx *ctx, uintptr_t key, int *rowp,
			int *colp);
bool fyai_ui_tile_pos(struct fyai_ctx *ctx, struct fytim_surface *sf,
		      int *rowp, int *colp);
/* The transcript block that holds the keys, or 0. */
uintptr_t fyai_ui_inline_focused(const struct fyai_ctx *ctx);
/* @margin with the focus edge in its first column, in @buf, or @margin when
 * it does not start with a blank. */
const char *fyai_ui_inline_margin(struct fyai_ctx *ctx, const char *margin,
				  char *buf, size_t size);
/* Drop the transcript block of @key without a commit. */
void fyai_ui_inline_drop(struct fyai_ctx *ctx, uintptr_t key);
/* Drop the block of @key at once: it ended with no rows to wait for. */
void fyai_ui_inline_discard(struct fyai_ctx *ctx, uintptr_t key);
struct fytim_workband *fyai_ui_work_tile_create(struct fyai_ctx *ctx);
void fyai_ui_work_tile_destroy(struct fyai_ctx *ctx,
			       struct fytim_workband *band, bool commit);
/* Return the granted tile width, or zero before layout. */
int fyai_ui_work_tile_cols(struct fyai_ctx *ctx,
			   const struct fytim_workband *band);
void fyai_ui_workband_update(struct fyai_ctx *ctx,
			     struct fytim_workband *band,
			     const char *title, const char *body, size_t len,
			     const char *first_margin);
void fyai_ui_shell_workband_update(struct fyai_ctx *ctx,
				   struct fytim_workband *band,
				   const char *title, const char *command,
				   const char *body, size_t len,
				   const char *first_margin);
void fyai_ui_tool_begin(struct fyai_ctx *ctx, const char *title);
void fyai_ui_shell_begin(struct fyai_ctx *ctx, const char *title,
			 const char *command);
void fyai_ui_tool_update(struct fyai_ctx *ctx, const char *body, size_t len);
void fyai_ui_tool_end(struct fyai_ctx *ctx, bool ok, const char *cause,
		      const struct fyai_tool_meter *meter);
void fyai_ui_pane_begin(struct fyai_ctx *ctx);
void fyai_ui_pane_end(struct fyai_ctx *ctx, const char *title, bool error,
		      bool show_output);
/*
 * The output that the last pane drew into the transcript, with
 * display/command_output set to transcript, or NULL. The caller frees it.
 */
/* The output of the next command is a status: it goes to the panel and not
 * to the transcript, whatever display/command_output says. */
void fyai_ui_pane_status(struct fyai_ctx *ctx, bool status);
char *fyai_ui_pane_take(struct fyai_ctx *ctx);
/*
 * Capture what the sink presents, and take it: the renderer of the UI model
 * makes the rows of an entry of the log store this way. The caller frees the
 * rows; NULL with a diagnostic.
 */
void fyai_ui_pane_capture(struct fyai_ctx *ctx);
char *fyai_ui_pane_captured(struct fyai_ctx *ctx, size_t *lenp);
/*
 * Show @len bytes of @rows, the output of the command @title, at @level, as
 * the output of a command is placed. The renderer of the UI model calls it
 * for each new entry of the log store.
 */
void fyai_ui_log_show(struct fyai_ctx *ctx, const char *title, bool error,
		      enum fyai_error_type level, bool show_output,
		      bool command, const char *rows, size_t len);
void fyai_ui_diag_drain(struct fyai_ctx *ctx, const char *title);

/* A grid of terminal cells displayed in a work band. */
struct fytim_surface *fyai_ui_surface_open(struct fyai_ctx *ctx, int rows,
					   int cols);
void fyai_ui_surface_close(struct fyai_ctx *ctx, struct fytim_surface *sf);
int fyai_ui_surface_resize(struct fytim_surface *sf, int rows, int cols);
int fyai_ui_surface_request_rows(struct fytim_surface *sf, int rows);
/*
 * Rebuild the right-side input-header panel. It toggles the work pane and
 * reports active user shells, model shells, and sub-agents. Omit it when the
 * pane is visible and no work is active.
 */
void fyai_ui_panel_update(struct fyai_ctx *ctx);
/* Collapse @sf to its header, with no terminal rows. */
int fyai_ui_surface_set_collapsed(struct fytim_surface *sf, bool collapsed);
/* The rows the grid of @sf was given: by the page when the page draws it. */
int fyai_ui_surface_granted_rows(struct fyai_ctx *ctx,
				 const struct fytim_surface *sf);
/* The columns the grid was given: the width less the margin. */
int fyai_ui_surface_granted_cols(struct fyai_ctx *ctx,
				 const struct fytim_surface *sf);
/* The margin, its columns, and the ground and its mix, that @sf stands in. */
void fyai_ui_surface_chrome(const struct fytim_surface *sf,
			    const char **marginp, int *colsp, uint32_t *bgp,
			    int *mixp);
/* Blank the grid: the tile is no longer drawing its program. */
int fyai_ui_surface_clear(struct fytim_surface *sf);
/* Limit grid height; zero accepts all granted rows. */
/* Bind the tile of @sf or @band to its page slot "tile:@slot". */
void fyai_ui_tile_bind(struct fytim_surface *sf, struct fytim_workband *band,
		       unsigned int slot);
/* Rows the tile of @sf or @band asks for, head and foot included. */
int fyai_ui_tile_rows(const struct fytim_surface *sf,
		      const struct fytim_workband *band);
/* Draw the part of the tile page of @sf that @present asks for. */
void fyai_ui_surface_set_view(struct fytim_surface *sf, int present);
int fyai_ui_surface_set_max_rows(struct fytim_surface *sf, int rows);
/* Show or hide the surface's emulated program cursor. */
int fyai_ui_surface_cursor_visible(struct fytim_surface *sf, bool visible);
/*
 * The keyboard-focus look, from the theme: the ground of a tile that holds the
 * keys into *@bgp (true when none is configured and the margin is reversed
 * instead), the session margin with its first column replaced by the edge
 * marker, and the hint row of the status. Tile chrome applies them with
 * fyai_chrome_focus().
 */
bool fyai_ui_focus_ground(const struct fyai_ctx *ctx, bool focused,
			  uint32_t *bgp);
const char *fyai_ui_focus_margin(struct fyai_ctx *ctx, char *buf, size_t size);
void fyai_ui_set_hint(struct fyai_ctx *ctx, const char *hint);
/* The SGR pair of the palette @role, else of the theme element @element (an
 * enum fymd_style_element). Both NULL when the element is not styled. */
void fyai_ui_theme_pair(struct fyai_ctx *ctx, const char *role, int element,
			const char **onp, const char **offp);
int fyai_ui_surface_set_title(struct fytim_surface *sf, const char *top,
			      const char *bottom);
/* Copy what changed in @view onto @sf. Returns 1 when it published. */
int fyai_ui_surface_publish(struct fytim_surface *sf,
			    struct fyai_terminal_view *view);
/* Ask for a frame: the content of a surface changed. */
void fyai_ui_wake(struct fyai_ctx *ctx);
void fyai_ui_completion_refresh(struct fyai_ctx *ctx);
void fyai_ui_settle(struct fyai_ctx *ctx);

/* The terminal geometry the display last sampled, in cells. */
int fyai_ui_size(struct fyai_ctx *ctx, int *cols, int *rows);
/* The state a surface's title row shows. */
enum fyai_ui_mark {
	FYAI_UI_MARK_RUNNING,	/* the program is still there */
	FYAI_UI_MARK_OK,
	FYAI_UI_MARK_FAILED
};

/* The mark of the state @mark at animation @frame, padded to the gutter
 * width; the interval of its animation goes to @interval_msp. The caller frees
 * it. */
char *fyai_ui_indicator(struct fyai_ctx *ctx, enum fyai_ui_mark mark,
			size_t frame, unsigned int *interval_msp);
/* Append the command row of a tile head to @out. */
int fyai_ui_append_shell_command(struct fyai_cfg *cfg,
				 struct fyai_buf *out,
				 const char *command);

/* Keep the last screen: it goes into the transcript and @sf is retired. */
void fyai_ui_surface_commit(struct fyai_ctx *ctx, struct fytim_surface *sf);
void fyai_ui_surface_retire(struct fyai_ctx *ctx, struct fytim_surface *sf);
/* Zoom one tile to the pane; NULL restores the grid. */
int fyai_ui_surface_zoom(struct fyai_ctx *ctx, struct fytim_surface *sf);
/* Copy @len bytes of @text to the clipboard of the terminal. 0, or -1. */
int fyai_ui_copy(struct fyai_ctx *ctx, const char *text, size_t len);

/* Give the keys to @sf; @cb receives the bytes a terminal would send. */
int fyai_ui_surface_keys(struct fyai_ctx *ctx, struct fytim_surface *sf,
			 bool take, fyai_ui_keys_fn cb, void *user);

/*
 * Whether the chunk of keys that a keys callback gets is a paste. A long paste
 * comes in more chunks: @startp says that the chunk starts the paste, and
 * @endp that it ends it. The last chunk can be empty.
 */
bool fyai_ui_keys_paste(struct fyai_ctx *ctx, bool *startp, bool *endp);

/* Return an unconsumed input-frame suffix to the current input owner. */
int fyai_ui_keys_return(struct fyai_ctx *ctx, const char *data, size_t len);

#endif
