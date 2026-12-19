/* SPDX-License-Identifier: MIT */
#ifndef FYAI_TERMINAL_VIEW_H
#define FYAI_TERMINAL_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "utils.h"
#include "fyai_shell_capture.h"

/* The size used when no argument, setting, or real terminal supplies one. */
#define FYAI_TTY_ROWS_DEFAULT	24
#define FYAI_TTY_COLS_DEFAULT	80

/* A command's plain line log and interpreted terminal screen. */
struct fyai_terminal_view;
struct fyai_ctx;

enum fyai_terminal_read {
	FYAITR_NEW,	/* what appeared since the previous read */
	FYAITR_SCREEN,	/* the visible screen */
	FYAITR_ALL,	/* everything the command has produced */
	FYAITR_REGION,	/* a rectangle of the visible screen */
};

struct fyai_terminal_region {
	int row;
	int col;
	int rows;
	int cols;
};

struct fyai_terminal_view *fyai_terminal_view_create(struct fyai_ctx *ctx,
						     int rows, int cols,
						     size_t max_bytes);
void fyai_terminal_view_destroy(struct fyai_terminal_view *view);

/* Give the view the bytes the program wrote to its terminal. */
int fyai_terminal_view_feed(struct fyai_terminal_view *view, const char *data,
			    size_t len);
void fyai_terminal_view_resize(struct fyai_terminal_view *view, int rows,
			       int cols);

/* Report completed lines until the program starts addressing the screen. */
void fyai_terminal_view_line_cb(struct fyai_terminal_view *view,
				shell_output_fn cb, void *userdata);

/*
 * A program can send a query to its terminal. It asks for the terminal type
 * or for the cursor position, and it waits for the reply. The view is that
 * terminal, thus the view makes the reply. The owner of the view must write
 * the reply to the program. Without a reply the program waits for its own
 * time limit, and it then reads the next input bytes as the reply.
 */
typedef void (*fyai_terminal_reply_fn)(const char *data, size_t len,
				       void *userdata);
void fyai_terminal_view_reply_cb(struct fyai_terminal_view *view,
				 fyai_terminal_reply_fn cb, void *userdata);

/*
 * Start or end a paste to the program. When the program asked for bracketed
 * paste, @cb gets the marker; else nothing happens. @cb is the path of the
 * keys, not the reply callback: a mirror sends no replies, but its keys go to
 * the owner of the program.
 */
void fyai_terminal_view_paste(struct fyai_terminal_view *view, bool start,
			      fyai_terminal_reply_fn cb, void *userdata);

/* The maximum time to wait when the terminal is not ready for a reply. */
#define FYAI_TERMINAL_REPLY_WAIT_MS	50

/* Write a reply to the terminal of a program that this process holds. */
void fyai_terminal_reply_write(int fd, const char *data, size_t len);

bool fyai_terminal_view_screen_mode(const struct fyai_terminal_view *view);
bool fyai_terminal_view_binary(const struct fyai_terminal_view *view);
/* Whether the program ever entered the alternate screen: a full-screen
 * program, which leaves nothing on the primary screen. */
bool fyai_terminal_view_used_alt_screen(const struct fyai_terminal_view *view);
size_t fyai_terminal_view_raw_bytes(const struct fyai_terminal_view *view);
void fyai_terminal_view_size(const struct fyai_terminal_view *view, int *rowsp,
			     int *colsp);


/*
 * Tell whether a program that writes to a pipe writes for a terminal. A pipe has
 * none, yet some programs send control sequences to it, move the cursor, or
 * overwrite a row with a carriage return or a backspace. The sniffer reads the
 * bytes as they come and says so, so that the owner can give them to a view
 * from then on.
 */
struct fyai_terminal_sniff {
	bool pending_cr;	/* the last byte was a carriage return */
};

/* True when @data, with what came before it, holds such a byte. */
bool fyai_terminal_sniff(struct fyai_terminal_sniff *sniff, const char *data,
			 size_t len);

/* Public cell and damage types for rendering an interpreted screen. */
#define FYAI_TERM_CELL_CHARS	6

struct fyai_term_color {
	bool is_default;	/* the colour of the terminal, not one chosen */
	/* A terminal without 24-bit colour gets a palette index: the entry of
	 * its own palette for 0 to 15, the nearest of the 256 colours else. */
	bool indexed;
	unsigned char index;
	unsigned char r, g, b;
};

/* The xterm 256-colour entry nearest to an RGB colour, from 16 to 255. */
unsigned char fyai_term_nearest_256(unsigned char r, unsigned char g, unsigned char b);

/* The value of @c as a cell colour of the display library. */
uint32_t fyai_term_color_value(const struct fyai_term_color *c);

struct fyai_term_cell {
	uint32_t chars[FYAI_TERM_CELL_CHARS];	/* base then combining */
	int width;				/* 2 for a double-width glyph */
	struct fyai_term_color fg;
	struct fyai_term_color bg;
	bool bold;
	bool underline;
	bool italic;
	bool blink;
	bool reverse;
	bool strike;
};

/* One cell of the visible screen. False when @row or @col is outside it. */
bool fyai_terminal_view_cell(const struct fyai_terminal_view *view, int row,
			     int col, struct fyai_term_cell *cell);

/*
 * Scroll @delta rows into history. A negative value scrolls toward the live
 * screen. Clamp at both ends. Alternate screens have no history. Return true
 * if the visible rows changed.
 */
bool fyai_terminal_view_scroll(struct fyai_terminal_view *view, int delta);

/*
 * Retain at most @rows history rows; zero disables history. Shrinking drops
 * the oldest rows and clamps the scroll offset. History is disabled until
 * this function is called. Return -1 on allocation failure without changing
 * the current history.
 */
int fyai_terminal_view_set_history(struct fyai_terminal_view *view, int rows);

/* Show the live screen again. True when the view was scrolled back. */
/* True while the program of @view asks for mouse reports. */
bool fyai_terminal_view_mouse(const struct fyai_terminal_view *view);
/* True when it asks for motion too: it wants the drag for itself. */
bool fyai_terminal_view_mouse_motion(const struct fyai_terminal_view *view);
bool fyai_terminal_view_scroll_live(struct fyai_terminal_view *view);

/* Return the total scroll extent and the first visible row. */
void fyai_terminal_view_scroll_extent(const struct fyai_terminal_view *view,
				      int *totalp, int *topp);

/* Where the program left its cursor, and whether it asked for it to show. */
void fyai_terminal_view_cursor(const struct fyai_terminal_view *view,
			       int *rowp, int *colp, bool *visiblep);

/*
 * The rows that changed since the previous call, inclusive, and false when
 * nothing did. Taking the damage clears it, so a renderer paints each
 * change one time.
 */
bool fyai_terminal_view_take_damage(struct fyai_terminal_view *view,
				    int *firstp, int *lastp);

/* True when a paint has work: a changed row, or a cursor that moved. */
bool fyai_terminal_view_dirty(const struct fyai_terminal_view *view);

/* Mark the whole screen as changed; the next paint draws all of it. */
void fyai_terminal_view_damage_all(struct fyai_terminal_view *view);

/* Treat a bare line feed as a complete newline. */
void fyai_terminal_view_cooked(struct fyai_terminal_view *view, bool cooked);

/*
 * Read the view. The caller owns the returned string. @region applies to
 * FYAITR_REGION only. FYAITR_NEW moves the read mark; the other reads do not.
 */
char *fyai_terminal_view_read(struct fyai_terminal_view *view,
			      enum fyai_terminal_read what,
			      const struct fyai_terminal_region *region,
			      size_t *lenp);

/*
 * Append the visible rows of @view to @out as text with SGR styles, one line
 * for each row, each after @margin when it is not NULL. A row does not keep
 * the blanks that end it. With @cursor, a visible cursor is drawn reversed.
 * Returns 0, or -1 when memory runs out.
 */
struct fyai_buf;
int fyai_terminal_view_rows_sgr(const struct fyai_terminal_view *view,
				const char *margin, bool cursor,
				struct fyai_buf *out);

/* Return the owned prompt row nearest the cursor, or NULL. */
char *fyai_terminal_view_last_line(const struct fyai_terminal_view *view);

#endif
