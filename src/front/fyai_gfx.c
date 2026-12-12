/*
 * fyai_gfx.c - the kitty graphics protocol, with unicode placeholders
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>

#include "fyai_auth_util.h"
#include "fyai_gfx.h"
#include "fyai_gfx_diacritics.h"

#define GFX_CHUNK 4096
#define GFX_PLACEHOLDER 0x10EEEEu

static int gfx_box_ok(int cols, int rows)
{
	return cols >= 1 && cols <= FYAI_GFX_MAX_CELLS && rows >= 1 &&
	       rows <= FYAI_GFX_MAX_CELLS;
}

/* FNV-1a, over one byte more of the key. */
static uint32_t gfx_hash(uint32_t h, uint8_t byte)
{
	return (h ^ byte) * 16777619u;
}

uint32_t fyai_gfx_id(const char *digest, int cols, int rows)
{
	uint32_t h = 2166136261u;

	if (!digest || !*digest || !gfx_box_ok(cols, rows))
		return 0;
	for (; *digest; digest++)
		h = gfx_hash(h, (uint8_t)*digest);
	h = gfx_hash(h, (uint8_t)cols);
	h = gfx_hash(h, (uint8_t)((unsigned int)cols >> 8));
	h = gfx_hash(h, (uint8_t)rows);
	h = gfx_hash(h, (uint8_t)((unsigned int)rows >> 8));
	h = (h ^ (h >> 24)) & 0xFFFFFFu;
	return h ? h : 1;
}

int fyai_gfx_box(unsigned int px_w, unsigned int px_h, unsigned int cell_w,
		 unsigned int cell_h, int max_cols, int max_rows, int *cols,
		 int *rows)
{
	unsigned long long w, h;
	unsigned long long c, r;
	unsigned int box_w, box_h;

	if (!px_w || !px_h || max_cols < 1 || max_rows < 1 || !cols || !rows)
		return -1;
	if (!cell_w)
		cell_w = 8;
	if (!cell_h)
		cell_h = 16;
	if (max_cols > FYAI_GFX_MAX_CELLS)
		max_cols = FYAI_GFX_MAX_CELLS;
	if (max_rows > FYAI_GFX_MAX_CELLS)
		max_rows = FYAI_GFX_MAX_CELLS;

	/* The room that the limits give, in pixels. */
	if (FY_MUL_OVERFLOW((unsigned int)max_cols, cell_w, &box_w) ||
	    FY_MUL_OVERFLOW((unsigned int)max_rows, cell_h, &box_h))
		return -1;

	/* Work in pixels: the image size, shrunk by the larger of the two
	 * ratios against that room. */
	w = px_w;
	h = px_h;
	if (w > box_w) {
		h = h * box_w / w;
		w = box_w;
	}
	if (h > box_h) {
		w = w * box_h / h;
		h = box_h;
	}
	c = (w + cell_w - 1) / cell_w;
	r = (h + cell_h - 1) / cell_h;
	if (c < 1)
		c = 1;
	if (r < 1)
		r = 1;
	if (c > (unsigned long long)max_cols)
		c = (unsigned long long)max_cols;
	if (r > (unsigned long long)max_rows)
		r = (unsigned long long)max_rows;
	*cols = (int)c;
	*rows = (int)r;
	return 0;
}

/* Append the chunks of @b64; @format is the f= key and what goes with it. */
static int gfx_send(struct fyai_buf *out, uint32_t id, const char *format,
		    const char *b64, size_t b64_len, int cols, int rows)
{
	char head[128];
	size_t off = 0, n;
	int first = 1, more;

	if (!out || !id || !b64 || !b64_len || !gfx_box_ok(cols, rows))
		return -1;
	while (off < b64_len) {
		n = b64_len - off;
		if (n > GFX_CHUNK)
			n = GFX_CHUNK;
		more = off + n < b64_len;
		if (first)
			snprintf(head, sizeof head,
				 "\x1b_Ga=T,U=1,%s,i=%u,c=%d,r=%d,q=2,m=%d;",
				 format, (unsigned int)id, cols, rows, more);
		else
			snprintf(head, sizeof head, "\x1b_Gm=%d,q=2;", more);
		if (fyai_buf_append(out, head) ||
		    fyai_buf_append_data(out, b64 + off, n) ||
		    fyai_buf_append_data(out, "\x1b\\", 2))
			return -1;
		off += n;
		first = 0;
	}
	return 0;
}

int fyai_gfx_transmit(struct fyai_buf *out, uint32_t id, const char *b64,
		      size_t b64_len, int cols, int rows)
{
	return gfx_send(out, id, "f=100", b64, b64_len, cols, rows);
}

int fyai_gfx_transmit_blank(struct fyai_buf *out, uint32_t id, int px_w,
			    int px_h, int cols, int rows, int failed)
{
	unsigned char *rgb;
	char format[48], *b64;
	int x, y, d, rc;
	size_t len;
	bool ink;

	if (px_w < 2 || px_h < 2 || px_w > 4096 || px_h > 4096)
		return -1;
	len = (size_t)px_w * (size_t)px_h * 3;
	rgb = malloc(len);
	if (!rgb)
		return -1;
	for (y = 0; y < px_h; y++)
		for (x = 0; x < px_w; x++) {
			d = x * (px_h - 1) / (px_w - 1);
			ink = !x || !y || x == px_w - 1 || y == px_h - 1 ||
			      (failed && (y == d || y == px_h - 1 - d));
			memset(rgb + 3 * ((size_t)y * px_w + x),
			       ink ? 0x90 : 0x50, 3);
		}
	b64 = fyai_base64_encode(rgb, len);
	free(rgb);
	if (!b64)
		return -1;
	snprintf(format, sizeof format, "f=24,s=%d,v=%d", px_w, px_h);
	rc = gfx_send(out, id, format, b64, strlen(b64), cols, rows);
	free(b64);
	return rc;
}

int fyai_gfx_row(struct fyai_buf *out, uint32_t id, int row, int cols)
{
	char sgr[40];
	int c;

	if (!out || !id || row < 0 || row >= FYAI_GFX_DIACRITICS_COUNT ||
	    cols < 1 || cols > FYAI_GFX_DIACRITICS_COUNT)
		return -1;
	snprintf(sgr, sizeof sgr, "\x1b[38;2;%u;%u;%um",
		 (unsigned int)((id >> 16) & 0xFF),
		 (unsigned int)((id >> 8) & 0xFF), (unsigned int)(id & 0xFF));
	if (fyai_buf_append(out, sgr))
		return -1;
	for (c = 0; c < cols; c++)
		if (fyai_buf_append_utf8(out, GFX_PLACEHOLDER) ||
		    fyai_buf_append_utf8(out, fyai_gfx_diacritics[row]) ||
		    fyai_buf_append_utf8(out, fyai_gfx_diacritics[c]))
			return -1;
	return fyai_buf_append(out, "\x1b[39m");
}

int fyai_gfx_delete(struct fyai_buf *out, uint32_t id)
{
	char seq[48];

	if (!out || !id)
		return -1;
	snprintf(seq, sizeof seq, "\x1b_Ga=d,d=I,i=%u,q=2\x1b\\",
		 (unsigned int)id);
	return fyai_buf_append(out, seq);
}

/* The bytes of the escape sequence that starts at @s, or 0. */
static size_t gfx_escape(const char *s, const char *end)
{
	const char *p;

	if (end - s < 2 || s[0] != '\x1b')
		return 0;
	if (s[1] == '[') {
		for (p = s + 2; p < end; p++)
			if (*p >= 0x40 && *p <= 0x7e)
				return (size_t)(p + 1 - s);
	} else if (s[1] == ']') {
		for (p = s + 2; p < end; p++) {
			if (*p == '\a')
				return (size_t)(p + 1 - s);
			if (*p == '\x1b' && p + 1 < end && p[1] == '\\')
				return (size_t)(p + 2 - s);
		}
	}
	return 2;
}

int fyai_gfx_pad(enum fymd_image_align align, int room, int cols)
{
	int spare = room - cols;

	if (spare <= 0)
		return 0;
	if (align == FYMD_IMG_CENTER)
		return spare / 2;
	return align == FYMD_IMG_RIGHT ? spare : 0;
}

int fyai_gfx_spaces(struct fyai_buf *out, int n)
{
	for (; n > 0; n--)
		if (fyai_buf_append(out, " "))
			return -1;
	return 0;
}

int fyai_gfx_cols(const char *s, const char *end)
{
	size_t skip;
	int cols = 0;

	while (s < end) {
		skip = gfx_escape(s, end);
		if (skip) {
			s += skip;
			continue;
		}
		if (((unsigned char)*s & 0xc0) != 0x80)
			cols++;
		s++;
	}
	return cols;
}
