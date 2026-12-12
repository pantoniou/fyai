/*
 * fyai_gfx_test.c - unit tests for the kitty graphics encoder
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_gfx.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(gfx, id_from_digest, gfx_id)
FYAI_TEST_ENTRY(gfx, box_keeps_the_ratio, gfx_box)
FYAI_TEST_ENTRY(gfx, box_refuses_empty, gfx_box_bad)
FYAI_TEST_ENTRY(gfx, transmit_one_chunk, gfx_transmit_one)
FYAI_TEST_ENTRY(gfx, transmit_chunks, gfx_transmit_chunks)
FYAI_TEST_ENTRY(gfx, transmit_refuses_bad_input, gfx_transmit_bad)
FYAI_TEST_ENTRY(gfx, row_of_placeholders, gfx_row)
FYAI_TEST_ENTRY(gfx, row_limits, gfx_row_bad)
FYAI_TEST_ENTRY(gfx, delete_image, gfx_delete)
FYAI_TEST_ENTRY(gfx, blank_holds_the_box, gfx_blank)
FYAI_TEST_ENTRY(gfx, pad_follows_the_alignment, gfx_pad)

static int failures;

static void expect_int(const char *what, long long got, long long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s\n  got:  %lld\n  want: %lld\n", what, got,
		want);
	failures++;
}

static void expect_str(const char *what, const char *got, const char *want)
{
	if (got && !strcmp(got, want))
		return;
	fprintf(stderr, "FAIL %s\n  got:  \"%s\"\n  want: \"%s\"\n", what,
		got ? got : "(null)", want);
	failures++;
}

static const char *buf_text(struct fyai_buf *b)
{
	fyai_buf_append_data(b, "", 1);
	b->len--;
	return b->data;
}

int gfx_id(void)
{
	uint32_t id;

	failures = 0;
	id = fyai_gfx_id("ab12cdef", 10, 5);
	expect_int("24 bits", id > 0 && id < (1u << 24), 1);
	expect_int("stable", fyai_gfx_id("ab12cdef", 10, 5), id);
	expect_int("other image", fyai_gfx_id("ab12cdf0", 10, 5) != id, 1);
	expect_int("other width", fyai_gfx_id("ab12cdef", 11, 5) != id, 1);
	expect_int("swapped box", fyai_gfx_id("ab12cdef", 5, 10) != id, 1);
	expect_int("null", fyai_gfx_id(NULL, 1, 1), 0);
	expect_int("empty", fyai_gfx_id("", 1, 1), 0);
	expect_int("no cols", fyai_gfx_id("ab", 0, 1), 0);
	expect_int("no rows", fyai_gfx_id("ab", 1, 0), 0);
	return failures;
}

int gfx_box(void)
{
	int c = 0, r = 0;

	failures = 0;
	/* Small: its own size, in whole cells. */
	expect_int("small", fyai_gfx_box(80, 160, 8, 16, 100, 40, &c, &r), 0);
	expect_int("small cols", c, 10);
	expect_int("small rows", r, 10);
	/* Wide: the columns limit decides, the rows follow. */
	fyai_gfx_box(1600, 800, 8, 16, 80, 40, &c, &r);
	expect_int("wide cols", c, 80);
	expect_int("wide rows", r, 20);
	/* Tall: the rows limit decides. */
	fyai_gfx_box(800, 1600, 8, 16, 100, 20, &c, &r);
	expect_int("tall rows", r, 20);
	expect_int("tall cols", c, 20);
	/* Unknown cell size is 8 by 16. */
	fyai_gfx_box(80, 160, 0, 0, 100, 40, &c, &r);
	expect_int("default cell cols", c, 10);
	expect_int("default cell rows", r, 10);
	/* A speck is one cell. */
	fyai_gfx_box(1, 1, 8, 16, 100, 40, &c, &r);
	expect_int("speck cols", c, 1);
	expect_int("speck rows", r, 1);
	/* A limit above the table is cut to it. */
	fyai_gfx_box(100000, 100, 1, 1, 1000, 1000, &c, &r);
	expect_int("table cols", c, FYAI_GFX_MAX_CELLS);
	return failures;
}

int gfx_box_bad(void)
{
	int c = 7, r = 7;

	failures = 0;
	expect_int("no width", fyai_gfx_box(0, 10, 8, 16, 80, 40, &c, &r), -1);
	expect_int("no height", fyai_gfx_box(10, 0, 8, 16, 80, 40, &c, &r), -1);
	expect_int("no cols", fyai_gfx_box(10, 10, 8, 16, 0, 40, &c, &r), -1);
	expect_int("no rows", fyai_gfx_box(10, 10, 8, 16, 80, 0, &c, &r), -1);
	expect_int("left alone", c * 10 + r, 77);
	return failures;
}

int gfx_transmit_one(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	expect_int("rc", fyai_gfx_transmit(&b, 0xab12cd, "QUJD", 4, 10, 5), 0);
	expect_str("seq", buf_text(&b),
		   "\x1b_Ga=T,U=1,f=100,i=11211469,c=10,r=5,q=2,m=0;QUJD\x1b\\");
	fyai_buf_free(&b);
	return failures;
}

int gfx_transmit_chunks(void)
{
	struct fyai_buf b = { 0 };
	char *data;
	const char *p;
	int n = 0;

	failures = 0;
	data = malloc(9000);
	if (!data) {
		failures++;
		return failures;
	}
	memset(data, 'A', 9000);
	expect_int("rc", fyai_gfx_transmit(&b, 5, data, 9000, 3, 2), 0);
	free(data);
	buf_text(&b);
	for (p = b.data; (p = strstr(p, "\x1b_G")); p++)
		n++;
	expect_int("three chunks", n, 3);
	expect_int("first", strstr(b.data, "i=5,c=3,r=2,q=2,m=1;") != NULL, 1);
	expect_int("middle", strstr(b.data, "\x1b_Gm=1,q=2;") != NULL, 1);
	expect_int("last", strstr(b.data, "\x1b_Gm=0,q=2;") != NULL, 1);
	/* Each chunk is at most 4096 characters. */
	expect_int("size", b.len, 9000 + 3 * 2 + (int)strlen(
		   "\x1b_Ga=T,U=1,f=100,i=5,c=3,r=2,q=2,m=1;") +
		   (int)strlen("\x1b_Gm=1,q=2;") +
		   (int)strlen("\x1b_Gm=0,q=2;"));
	fyai_buf_free(&b);
	return failures;
}

int gfx_transmit_bad(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	expect_int("id 0", fyai_gfx_transmit(&b, 0, "QUJD", 4, 1, 1), -1);
	expect_int("no data", fyai_gfx_transmit(&b, 1, "", 0, 1, 1), -1);
	expect_int("null", fyai_gfx_transmit(&b, 1, NULL, 4, 1, 1), -1);
	expect_int("no cols", fyai_gfx_transmit(&b, 1, "QUJD", 4, 0, 1), -1);
	expect_int("too many rows",
		   fyai_gfx_transmit(&b, 1, "QUJD", 4, 1,
				     FYAI_GFX_MAX_CELLS + 1), -1);
	expect_int("nothing written", b.len, 0);
	fyai_buf_free(&b);
	return failures;
}

int gfx_row(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	/* Row 1, two columns: U+10EEEE U+030D U+0305, U+10EEEE U+030D U+030D. */
	expect_int("rc", fyai_gfx_row(&b, 0x0102ff, 1, 2), 0);
	expect_str("row", buf_text(&b),
		   "\x1b[38;2;1;2;255m"
		   "\xf4\x8e\xbb\xae\xcc\x8d\xcc\x85"
		   "\xf4\x8e\xbb\xae\xcc\x8d\xcc\x8d"
		   "\x1b[39m");
	fyai_buf_free(&b);
	return failures;
}

int gfx_row_bad(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	expect_int("id 0", fyai_gfx_row(&b, 0, 0, 1), -1);
	expect_int("negative row", fyai_gfx_row(&b, 1, -1, 1), -1);
	expect_int("row past table",
		   fyai_gfx_row(&b, 1, FYAI_GFX_MAX_CELLS, 1), -1);
	expect_int("no cols", fyai_gfx_row(&b, 1, 0, 0), -1);
	expect_int("last cell",
		   fyai_gfx_row(&b, 1, FYAI_GFX_MAX_CELLS - 1,
				FYAI_GFX_MAX_CELLS), 0);
	fyai_buf_free(&b);
	return failures;
}

int gfx_delete(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	expect_int("rc", fyai_gfx_delete(&b, 77), 0);
	expect_str("seq", buf_text(&b), "\x1b_Ga=d,d=I,i=77,q=2\x1b\\");
	expect_int("id 0", fyai_gfx_delete(&b, 0), -1);
	fyai_buf_free(&b);
	return failures;
}

int gfx_blank(void)
{
	struct fyai_buf b = { 0 };

	failures = 0;
	/* 2x2 grey pixels: all of them are the frame. */
	expect_int("rc", fyai_gfx_transmit_blank(&b, 9, 2, 2, 2, 1, 0), 0);
	expect_str("seq", buf_text(&b),
		   "\x1b_Ga=T,U=1,f=24,s=2,v=2,i=9,c=2,r=1,q=2,m=0;"
		   "kJCQkJCQkJCQkJCQ\x1b\\");
	b.len = 0;
	expect_int("narrow", fyai_gfx_transmit_blank(&b, 9, 1, 2, 1, 1, 0), -1);
	expect_int("huge", fyai_gfx_transmit_blank(&b, 9, 2, 5000, 1, 1, 0),
		   -1);
	expect_int("id 0", fyai_gfx_transmit_blank(&b, 0, 2, 2, 1, 1, 0), -1);
	expect_int("nothing written", b.len, 0);
	fyai_buf_free(&b);
	return failures;
}

int gfx_pad(void)
{
	failures = 0;
	expect_int("left", fyai_gfx_pad(FYMD_IMG_LEFT, 80, 20), 0);
	expect_int("center", fyai_gfx_pad(FYMD_IMG_CENTER, 80, 20), 30);
	expect_int("center odd", fyai_gfx_pad(FYMD_IMG_CENTER, 81, 20), 30);
	expect_int("right", fyai_gfx_pad(FYMD_IMG_RIGHT, 80, 20), 60);
	expect_int("full", fyai_gfx_pad(FYMD_IMG_RIGHT, 20, 20), 0);
	expect_int("too wide", fyai_gfx_pad(FYMD_IMG_CENTER, 10, 20), 0);
	expect_int("no room", fyai_gfx_pad(FYMD_IMG_RIGHT, 0, 5), 0);
	return failures;
}
