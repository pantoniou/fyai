/*
 * fyai_mdimage.h - the images of a Markdown document drawn in the terminal
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef FYAI_MDIMAGE_H
#define FYAI_MDIMAGE_H

#include <stdbool.h>
#include <stddef.h>

struct fyai_ctx;

/*
 * Whether the line of @len bytes at @line holds one image and nothing else,
 * after the blanks and the quote and list markers that start it. On true,
 * @prefix is the length of that start and @srcp is the malloc'd target of the
 * image, with its %XX escapes decoded.
 */
bool fyai_mdimage_line(const char *line, size_t len, size_t *prefix,
		       char **srcp);

/*
 * Render @md and write it with its images drawn, when the output is a terminal
 * that draws kitty graphics. An image that is alone on its line and names a
 * local file, relative to @dir (NULL for the working directory), is drawn;
 * any other stays as its text. Returns 1 when the document was written, 0
 * when there is nothing to draw and the caller writes it as usual, -1 on an
 * error of the output.
 */
int fyai_mdimage_render(struct fyai_ctx *ctx, const char *md,
			const char *dir);

/*
 * Draw the image that the @len bytes at @data hold, as `kitten icat` does,
 * through a converter when the terminal cannot draw its type. Returns 1 when
 * it was drawn, 0 when the bytes are not an image and the caller treats them
 * as text, -1 on an error, which is reported.
 */
int fyai_mdimage_show(struct fyai_ctx *ctx, const void *data, size_t len);

#endif /* FYAI_MDIMAGE_H */
