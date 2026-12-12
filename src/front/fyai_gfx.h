/*
 * fyai_gfx.h - the kitty graphics protocol, with unicode placeholders
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * fyai sends an image to the terminal one time, as a virtual placement with
 * an id. The page then holds text: rows of placeholder cells (U+10EEEE, a mark
 * for the row, a mark for the column) whose foreground colour is the id. The
 * terminal draws the image over those cells, so scrolling, clipping and the
 * cell diff of the UI need no knowledge of it. See doc/media.md.
 *
 * Nothing here writes to a terminal or reads a file: each function appends
 * bytes to a buffer.
 */
#ifndef FYAI_GFX_H
#define FYAI_GFX_H

#include <stddef.h>
#include <stdint.h>

#include <libfymd4c.h>

#include "fyai_buf.h"

/* The most rows or columns a placeholder can name. */
#define FYAI_GFX_MAX_CELLS 297

/*
 * The id of an image in a box of @cols by @rows cells: a hash of its digest
 * and of the box, never 0. The id is the foreground colour of its
 * placeholders, so it has 24 bits, and that colour is all that a cell of the
 * UI keeps. Each box of an image is therefore an image of its own to the
 * terminal. Returns 0 for no digest or a box outside 1 to FYAI_GFX_MAX_CELLS.
 */
uint32_t fyai_gfx_id(const char *digest, int cols, int rows);

/*
 * The box of cells for an image of @px_w by @px_h pixels on a terminal whose
 * cells are @cell_w by @cell_h pixels: as large as the image is, shrunk to fit
 * @max_cols by @max_rows with the aspect ratio kept, and at least 1 by 1. An
 * unknown cell size (0) is taken as 8 by 16. Returns -1 and leaves the box
 * alone when a pixel size or a limit is 0 or less.
 */
int fyai_gfx_box(unsigned int px_w, unsigned int px_h, unsigned int cell_w,
		 unsigned int cell_h, int max_cols, int max_rows, int *cols,
		 int *rows);

/*
 * Append the sequences that send a PNG, as @b64 (@b64_len base64 characters),
 * to the terminal as image @id with a virtual placement of @cols by @rows
 * cells, in chunks of at most 4096 characters. The sequence asks the terminal
 * to stay silent, so no reply reaches the input. Returns 0, or -1 for an id of 0, a
 * box outside 1 to FYAI_GFX_MAX_CELLS, or no data.
 */
int fyai_gfx_transmit(struct fyai_buf *out, uint32_t id, const char *b64,
		      size_t b64_len, int cols, int rows);

/*
 * Send an image of @px_w by @px_h grey pixels with a frame as image @id in a
 * box of @cols by @rows cells: it holds the box while the real one is made,
 * and a later transmit of the same id takes its place in every cell. With
 * @failed it is crossed out. Returns 0, or -1 as fyai_gfx_transmit() does, or
 * for a size outside 2 to 4096 pixels.
 */
int fyai_gfx_transmit_blank(struct fyai_buf *out, uint32_t id, int px_w,
			    int px_h, int cols, int rows, int failed);

/*
 * Append the text of row @row (from 0) of image @id: @cols placeholder cells
 * in the colour that names the id, then the default foreground, no newline.
 * Returns 0, or -1 for an id of 0 or a row or width outside the table.
 */
int fyai_gfx_row(struct fyai_buf *out, uint32_t id, int row, int cols);

/* Append the sequence that frees image @id and its data. 0, or -1 for id 0. */
int fyai_gfx_delete(struct fyai_buf *out, uint32_t id);

/*
 * The blank columns that go before an image of @cols columns, in a line that
 * has @room columns for it, to stand where @align says. Never negative: an
 * image wider than the room starts at the left.
 */
int fyai_gfx_pad(enum fymd_image_align align, int room, int cols);

/* Append @n blanks. Returns 0, or -1 when memory runs out. */
int fyai_gfx_spaces(struct fyai_buf *out, int n);

/* The columns of the narrow characters from @s to @end, escapes skipped. */
int fyai_gfx_cols(const char *s, const char *end);

#endif /* FYAI_GFX_H */
